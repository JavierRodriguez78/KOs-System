// KOS_SC_CERT_STORE (#620, kernel/docs/webserver-certstore.md): who may ask
// for what, the copies to and from Ring 3, and the store's disk (the mounted
// volume). The record logic is in cert_store_core.cpp.
#include <lib/cert_store.hpp>
#include <lib/cert_store_syscall.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <fs/filesystem.hpp>
#include <kernel/boot_options.hpp>
#include <memory/heap.hpp>
#include <memory/uaccess.hpp>
#include <process/scheduler.hpp>

namespace kos::lib {
namespace {
using namespace kos::common;
namespace uaccess = kos::memory::uaccess;
namespace store = cert_store;
using Context = process::UserProcessContext;

class VolumeDisk final : public store::Disk {
public:
    explicit VolumeDisk(fs::Filesystem& fs) : fs_(fs) {}
    int32_t Size(const char* path, uint32_t& size) override {
        uint8_t none = 0;
        size = 0;
        return fs_.ReadAt(P(path), 0, &none, 0, &size) < 0 ? KOS_SC_E_NOT_FOUND : KOS_SC_OK;
    }
    int32_t Read(const char* path, uint8_t* buf, uint32_t len) override {
        const int32_t r = fs_.ReadFile(P(path), buf, len);
        return r < 0 ? KOS_SC_E_IO : r;
    }
    int32_t Write(const char* path, const uint8_t* data, uint32_t len, bool append) override {
        return fs_.WriteFileMode(P(path), data, len, append) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
    }
    int32_t Rename(const char* from, const char* to) override {
        return fs_.Rename(P(from), P(to)) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
    }
    int32_t Remove(const char* path) override {
        return fs_.Remove(P(path)) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
    }
    int32_t MakeFolder(const char* path) override {
        if (fs_.DirExists(P(path))) return KOS_SC_OK;
        return fs_.Mkdir(P(path), 1) < 0 ? KOS_SC_E_IO : KOS_SC_OK;
    }
    int32_t Entry(const char* folder, uint32_t index, char* name, uint32_t cap) override {
        if (!fs_.DirExists(P(folder))) return KOS_SC_E_NOT_FOUND;
        struct Cursor { uint32_t index; char* out; uint32_t cap; bool found; } c{index, name, cap, false};
        const auto r = fs_.EnumDirV2(P(folder), [](const fs::DirEntryV2* e, void* raw) {
            auto& c = *static_cast<Cursor*>(raw);
            if (e->isDir) return true;
            if (c.index) { --c.index; return true; }
            uint32_t i = 0;
            for (; i + 1 < c.cap && e->name[i]; ++i) c.out[i] = char(e->name[i]);
            c.out[i] = 0;
            c.found = true;
            return false;
        }, &c);
        if (r < 0) return KOS_SC_E_IO;
        return c.found ? KOS_SC_OK : KOS_SC_E_NOT_FOUND;
    }
private:
    static const int8_t* P(const char* p) { return reinterpret_cast<const int8_t*>(p); }
    fs::Filesystem& fs_;
};

struct Work {
    kos_cert_request_t* request;
    uint8_t* chunk;       // STAGE: the caller's bytes; READ/CHAIN: out
    uint8_t* scratch;     // a whole record
};

int32_t Operate(fs::Filesystem& fs, void* raw) {
    auto& w = *static_cast<Work*>(raw);
    auto& q = *w.request;
    VolumeDisk disk(fs);
    switch (q.op) {
    case KOS_CERT_STAGE: return store::Stage(disk, q.name, q.offset, w.chunk, q.length);
    case KOS_CERT_COMMIT: return store::Commit(disk, q.name, w.scratch);
    case KOS_CERT_ABORT: return store::Abort(disk, q.name);
    case KOS_CERT_REMOVE: return store::Remove(disk, q.name);
    case KOS_CERT_STATUS: return store::Stamp(disk, q.name, q.total);
    case KOS_CERT_LIST: return store::Name(disk, q.offset, *reinterpret_cast<char(*)[20]>(q.name));
    case KOS_CERT_READ: case KOS_CERT_CHAIN: {
        uint32_t size = 0;
        const int32_t r = store::Load(disk, q.name, w.scratch, size);
        if (r < 0) return r;
        if (q.op == KOS_CERT_CHAIN) {
            kos_cert_head_t h;
            for (uint32_t i = 0; i < sizeof h; ++i) reinterpret_cast<uint8_t*>(&h)[i] = w.scratch[i];
            size = sizeof h + h.cert_len;    // never the key
        }
        q.total = size;
        if (q.offset > size) return KOS_SC_E_ARGUMENT;
        const uint32_t n = size - q.offset < q.length ? size - q.offset : q.length;
        for (uint32_t i = 0; i < n; ++i) w.chunk[i] = w.scratch[q.offset + i];
        return int32_t(n);
    }
    default: return KOS_SC_E_ARGUMENT;
    }
}

// What the trusted launch authorized for this process
bool Permitted(uint8_t grant, const char (&granted)[20], const kos_cert_request_t& q) {
    auto same = [&]() {
        for (uint32_t i = 0; i < sizeof granted; ++i) {
            if (granted[i] != q.name[i]) return false;
            if (!granted[i]) return true;
        }
        return false;
    };
    switch (q.op) {
    case KOS_CERT_STAGE: case KOS_CERT_COMMIT: case KOS_CERT_ABORT:
        return grant == Context::CertImport && same();
    case KOS_CERT_REMOVE: return grant == Context::CertRemove && same();
    case KOS_CERT_LIST: case KOS_CERT_CHAIN: return grant == Context::CertList;
    case KOS_CERT_READ: case KOS_CERT_STATUS: return grant == Context::CertLoad && same();
    default: return false;
    }
}

void Wipe(void* p, uint32_t n) {
    volatile uint8_t* b = static_cast<volatile uint8_t*>(p);
    while (n--) *b++ = 0;
}

}  // namespace

bool IsCertStorePath(const char* path) { return path && store::Within(path); }

int32_t DispatchCertStore(uint32_t a, uint32_t b, uint32_t c) {
    // A program sharing the kernel's memory could read any key: no store then
    if (kos::kernel::LegacyExecutionEnabled()) return KOS_SC_E_UNSUPPORTED;
    // The volume is CPU0's (the web server's file handles pin it there too)
    if (kos::arch::x86::smp::CurrentCpu() != 0) return KOS_SC_E_UNSUPPORTED;
    if (b != sizeof(kos_cert_request_t) || c) return KOS_SC_E_ARGUMENT;
    kos_cert_request_t q{};
    if (uaccess::CopyFromUser(&q, sizeof q, a, sizeof q) != uaccess::Result::Ok ||
        uaccess::CheckWritable(a, sizeof q) != uaccess::Result::Ok)
        return KOS_SC_E_ADDRESS;
    uint8_t grant = 0;
    char granted[20]{};
    if (!process::g_scheduler || !process::g_scheduler->GetCertGrant(grant, granted)) return KOS_SC_E_ACCESS;
    if (q.op == KOS_CERT_LIST) {
        for (auto& ch : q.name) ch = 0;
    } else {
        q.name[sizeof q.name - 1] = 0;
        if (!kos_cert_name_ok(q.name)) return KOS_SC_E_ARGUMENT;
    }
    if (!Permitted(grant, granted, q)) return KOS_SC_E_ACCESS;
    const bool moves_bytes = q.op == KOS_CERT_STAGE || q.op == KOS_CERT_READ || q.op == KOS_CERT_CHAIN;
    if (moves_bytes && (!q.length || q.length > KOS_CERT_CHUNK)) return KOS_SC_E_ARGUMENT;
    if (moves_bytes && uaccess::CheckWritable(q.buffer, q.length) != uaccess::Result::Ok &&
        q.op != KOS_CERT_STAGE)
        return KOS_SC_E_ADDRESS;

    const bool whole = q.op == KOS_CERT_COMMIT || q.op == KOS_CERT_READ || q.op == KOS_CERT_CHAIN;
    auto* chunk = static_cast<uint8_t*>(memory::Heap::Alloc(KOS_CERT_CHUNK));
    auto* scratch = whole ? static_cast<uint8_t*>(memory::Heap::Alloc(KOS_CERT_RECORD_MAX)) : nullptr;
    int32_t result = KOS_SC_E_MEMORY;
    if (chunk && (scratch || !whole)) {
        result = KOS_SC_OK;
        if (q.op == KOS_CERT_STAGE &&
            uaccess::CopyFromUser(chunk, KOS_CERT_CHUNK, q.buffer, q.length) != uaccess::Result::Ok)
            result = KOS_SC_E_ADDRESS;
        if (result == KOS_SC_OK) {
            Work w{&q, chunk, scratch};
            if (!fs::TryWithMountedFilesystem(Operate, &w, result)) result = KOS_SC_E_AGAIN;
        }
        if (result > 0 && uaccess::CopyToUser(q.buffer, chunk, KOS_CERT_CHUNK, uint32_t(result)) != uaccess::Result::Ok)
            result = KOS_SC_E_ADDRESS;
        if (result >= 0 && uaccess::CopyToUser(a, &q, sizeof q, sizeof q) != uaccess::Result::Ok)
            result = KOS_SC_E_ADDRESS;
    }
    // The key passes through here: nothing of it stays in the kernel heap
    if (chunk) { Wipe(chunk, KOS_CERT_CHUNK); memory::Heap::Free(chunk); }
    if (scratch) { Wipe(scratch, KOS_CERT_RECORD_MAX); memory::Heap::Free(scratch); }
    Wipe(&q, sizeof q);
    return result;
}

}  // namespace kos::lib
