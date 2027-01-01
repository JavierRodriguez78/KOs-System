// The x86-64 kernel's heap and the services common code expects (#389).
//
// - The heap: kernel/include/memory/heap64.hpp over the virtual range
//   vm64::kHeapBase.., grown 64 KiB at a time by kos64_heap_grow (vm64.cpp,
//   fresh RW NX pages). operator new/delete use it; delete really frees.
//   Called under the kernel lock (every caller holds it).
// - What kernel/src/fs/fat32.cpp includes by path (compat/README.md): the
//   TTY and logger (COM1, only with kos64.fsverbose), the i386 heap's
//   API, no thread counters, kos::sys::printf, CurrentListFlags,
//   Filesystem::WriteFile's default and g_fs_ptr.
#include <console/logger.hpp>
#include <console/tty.hpp>
#include <fs/filesystem.hpp>
#include <lib/stdio.hpp>
#include <memory/heap.hpp>
#include <memory/heap64.hpp>
#include <memory/vm64.hpp>
#include <process/thread_manager.hpp>


// COM1 (serial64.h, whose <stdint.h> types clash with filesystem.hpp's
// "using namespace kos::common")
extern "C" {
void kos64_putc(char c);
void kos64_puts(const char* s);
void kos64_put_hex(unsigned long long v);
void kos64_put_dec(unsigned long long v);
}

using u64 = kos::common::uint64_t;
using u32 = kos::common::uint32_t;
namespace hp = kos::heap64;

extern "C" u64 kos64_heap_grow(u64 bytes);
void* operator new(unsigned long, void* p) noexcept;

extern "C" {
int kos64_fs_verbose;
}

namespace {

struct VmGrower final : hp::Grower {
    u64 Grow(u64 bytes) override { return kos64_heap_grow(bytes); }
};
// No global constructors run in this kernel: both made in place
alignas(16) unsigned char g_grower_mem[sizeof(VmGrower)];
alignas(16) unsigned char g_heap_mem[sizeof(hp::Heap)];
hp::Heap* g_heap;

hp::Heap& TheHeap() {
    if (!g_heap) {
        // The first page is mapped by kos64_vm_start (vm64.cpp)
        g_heap = new (g_heap_mem) hp::Heap();
        g_heap->Init(kos::vm64::kHeapBase, kos::vm64::kHeapBase + kos::vm64::kPage, new (g_grower_mem) VmGrower());
    }
    return *g_heap;
}

}  // namespace

extern "C" void* kos64_heap_alloc(u64 bytes) { return TheHeap().Alloc(bytes); }
extern "C" void kos64_heap_free(void* p) {
    if (p && !TheHeap().Free(p)) kos64_puts("KOS64: heap: a free of something not allocated, refused\n");
}
extern "C" void kos64_heap_stats(u64* used, u64* region, u64* refused) {
    hp::Stats s;
    const bool ok = TheHeap().Check(&s);
    *used = s.used;
    *region = s.region;
    *refused = s.refused_frees + (ok ? 0 : 1000000);
}

void* operator new(unsigned long n) { return kos64_heap_alloc(n); }
void* operator new[](unsigned long n) { return kos64_heap_alloc(n); }
void operator delete(void* p) noexcept { kos64_heap_free(p); }
void operator delete[](void* p) noexcept { kos64_heap_free(p); }
void operator delete(void* p, unsigned long) noexcept { kos64_heap_free(p); }
void operator delete[](void* p, unsigned long) noexcept { kos64_heap_free(p); }

namespace kos {
namespace memory {
void* Heap::Alloc(kos::common::uint64_t size, kos::common::uint32_t align) {
    if (align > hp::kAlign) return nullptr;    // the heap's own 16 bytes cover the rest
    return kos64_heap_alloc(size);
}
void Heap::Free(void* ptr) { kos64_heap_free(ptr); }
}  // namespace memory

namespace console {
void TTY::Write(const kos::common::int8_t* s) { if (kos64_fs_verbose && s) kos64_puts(s); }
void TTY::PutChar(kos::common::int8_t c) { if (kos64_fs_verbose) kos64_putc(c); }
void TTY::WriteHex(kos::common::uint8_t v) {
    if (!kos64_fs_verbose) return;
    static const char d[] = "0123456789ABCDEF";
    kos64_putc(d[v >> 4]);
    kos64_putc(d[v & 15]);
}
void Logger::Log(const char* msg) {
    if (!kos64_fs_verbose || !msg) return;
    kos64_puts("KOS64: fs: ");
    kos64_puts(msg);
    kos64_puts("\n");
}
void Logger::LogKV(const char* key, const char* value) {
    if (!kos64_fs_verbose) return;
    kos64_puts("KOS64: fs: ");
    kos64_puts(key ? key : "");
    kos64_puts("=");
    kos64_puts(value ? value : "");
    kos64_puts("\n");
}
}  // namespace console

namespace process {
ThreadManager* g_thread_manager = nullptr;
}

namespace sys {
// The format as it is (no arguments): FAT32 only prints diagnostics with it
int printf(const char* fmt, ...) {
    if (kos64_fs_verbose && fmt) kos64_puts(fmt);
    return 0;
}
u32 CurrentListFlags() { return 0; }
}  // namespace sys

namespace fs {
Filesystem* g_fs_ptr = nullptr;
kos::common::int32_t Filesystem::WriteFile(const kos::common::int8_t* path, const kos::common::uint8_t* data,
                                           kos::common::uint32_t len) {
    (void)path;
    (void)data;
    (void)len;
    return -1;
}
}  // namespace fs
}  // namespace kos
