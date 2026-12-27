// The adaptive service's experiences, written to disk (#474).
// kernel/docs/cpu_experience.md.
#include <process/affinity.hpp>
#include <process/cpu_experience_service.hpp>
#include <process/cpu_telemetry.hpp>
#include <process/scheduler.hpp>
#include <process/cpu0.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <fs/filesystem.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>

namespace smp = kos::arch::x86::smp;
using kos::console::Logger;

namespace kos { namespace fs { extern Filesystem* g_fs_ptr; } }

namespace kos { namespace process { namespace experience {

namespace {

constexpr uint32_t kStackBytes = 16384;      // FAT32's writes, and a batch of records
constexpr uint32_t kPollMs = 1000;
constexpr uint32_t kMaxAgeUs = 60000000;     // a partial batch is written after a minute

// The kernel's files
// FAT32 and ATA are CPU 0 services (cpu0.hpp, #321): the writer and the
// trainer that use these run on any CPU, so each call moves to CPU 0 for
// its length and the thread is free again afterwards.
class KernelFiles final : public Files {
public:
    int32_t Size(const char* path) override {
        Cpu0Scope cpu0;
        fs::Filesystem* f = fs::g_fs_ptr;
        uint8_t none = 0;
        uint32_t size = 0;
        if (!f || f->ReadAt((const int8_t*)path, 0, &none, 0, &size) < 0) return -1;
        return size > 0x7FFFFFFFu ? -1 : (int32_t)size;
    }
    int32_t ReadAt(const char* path, uint32_t offset, uint8_t* buf, uint32_t len) override {
        Cpu0Scope cpu0;
        fs::Filesystem* f = fs::g_fs_ptr;
        return f ? f->ReadAt((const int8_t*)path, offset, buf, len, nullptr) : -1;
    }
    bool Write(const char* path, const uint8_t* data, uint32_t len, bool append) override {
        Cpu0Scope cpu0;
        fs::Filesystem* f = fs::g_fs_ptr;
        return f && f->WriteFileMode((const int8_t*)path, data, len, append) == (int32_t)len;
    }
    bool MakeDir(const char* path) override {
        Cpu0Scope cpu0;
        fs::Filesystem* f = fs::g_fs_ptr;
        return f && (f->Mkdir((const int8_t*)path, 1) >= 0 || f->DirExists((const int8_t*)path));
    }
    bool Remove(const char* path) override {
        Cpu0Scope cpu0;
        fs::Filesystem* f = fs::g_fs_ptr;
        return f && f->Remove((const int8_t*)path) >= 0;
    }
    bool Rename(const char* from, const char* to) override {
        Cpu0Scope cpu0;
        fs::Filesystem* f = fs::g_fs_ptr;
        return f && f->Rename((const int8_t*)from, (const int8_t*)to) == 0;
    }
};

smp::SpinLock g_lock;                        // the pending records and the state
Entry g_pending[kPending];
uint32_t g_pending_n = 0;
uint64_t g_oldest_us = 0;                    // when the oldest pending record came
bool g_flush = false;
bool g_writer = false;
State g_state;

Horizon g_horizon;                           // the adaptive service's thread only
Store g_store;                               // the writer's thread only
KernelFiles g_files;

// All the memory the store keeps, outside the writer's stack
static_assert(sizeof(g_pending) + sizeof(Horizon) + sizeof(Store) <= 8192, "the experience store's memory budget");

void hand_over(const Entry* e, uint32_t n) {
    if (!n) return;
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    for (uint32_t i = 0; i < n; ++i) {
        if (g_pending_n >= kPending) { ++g_state.dropped; continue; }
        if (!g_pending_n) g_oldest_us = telemetry::NowUs();
        g_pending[g_pending_n++] = e[i];
    }
    g_state.pending = g_pending_n;
    g_state.waiting = g_horizon.Waiting();
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void writer_entry() {
    bool told = false;
    Entry batch[kBatch];
    for (;;) {
        SchedulerAPI::SleepThread(kPollMs);
        if (g_store.GetStatus() == Status::Closed || g_store.GetStatus() == Status::NoDir) {
            if (!fs::g_fs_ptr) continue;
            const Status s = g_store.Open(g_files);
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            g_state.status = s;
            g_state.boot = g_store.Boot();
            g_state.segment = g_store.Segment();
            g_state.segment_fill = g_store.SegmentFill();
            g_state.total = g_store.NextNumber() - 1;
            smp::SpinUnlockIrqRestore(g_lock, f);
            if (s != Status::Ok) {
                if (!told) Logger::Log("CPU experience store: no directory, records kept in memory only");
                told = true;
                continue;
            }
            Logger::Log("CPU experience store: open (/var/lib/cpuadapt)");
        }
        uint32_t n = 0;
        {
            const uint32_t f = smp::SpinLockIrqSave(g_lock);
            const bool old = g_pending_n && telemetry::NowUs() - g_oldest_us >= kMaxAgeUs;
            if (g_pending_n >= kBatch || ((g_flush || old) && g_pending_n)) {
                n = g_pending_n < kBatch ? g_pending_n : kBatch;
                for (uint32_t i = 0; i < n; ++i) batch[i] = g_pending[i];
                for (uint32_t i = n; i < g_pending_n; ++i) g_pending[i - n] = g_pending[i];
                g_pending_n -= n;
                if (g_pending_n) g_oldest_us = telemetry::NowUs();
            }
            if (!g_pending_n) g_flush = false;
            g_state.pending = g_pending_n;
            smp::SpinUnlockIrqRestore(g_lock, f);
        }
        if (!n) continue;
        const uint64_t t0 = telemetry::NowUs();
        const bool ok = g_store.Append(g_files, batch, n);
        const uint32_t took = (uint32_t)(telemetry::NowUs() - t0);
        const uint32_t f = smp::SpinLockIrqSave(g_lock);
        if (ok) g_state.written += n;
        else { g_state.dropped += n; ++g_state.write_errors; }
        g_state.status = g_store.GetStatus();
        g_state.segment = g_store.Segment();
        g_state.segment_fill = g_store.SegmentFill();
            g_state.total = g_store.NextNumber() - 1;
        g_state.last_write_us = took;
        if (took > g_state.max_write_us) g_state.max_write_us = took;
        smp::SpinUnlockIrqRestore(g_lock, f);
        if (!ok && g_state.write_errors == 1) Logger::Log("CPU experience store: a write failed; records dropped");
    }
}

}  // namespace

void StartWriter() {
    uint32_t f = smp::SpinLockIrqSave(g_lock);
    const bool create = !g_writer;
    g_writer = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
    if (!create || !g_scheduler) return;
    // Normal priority on any CPU (#480): at low priority a busy desktop kept
    // it off the CPUs for over a minute, and the records waiting were dropped,
    // the busiest ones. It sleeps between batches: 2 KiB every ~32 s.
    if (!g_scheduler->CreateTask((void*)&writer_entry, kStackBytes, PRIORITY_NORMAL, "cpu-experience", nullptr, kos::process::affinity::kAny)) {
        f = smp::SpinLockIrqSave(g_lock);
        g_writer = false;
        smp::SpinUnlockIrqRestore(g_lock, f);
        Logger::Log("CPU experience store: no thread");
        return;
    }
    f = smp::SpinLockIrqSave(g_lock);
    g_state.writer = true;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

void Submit(const adaptive::Record& r, Charge charge) {
    Entry done[kWait + 1];
    hand_over(done, g_horizon.Push(r, charge, done));
}

void FlushSteps() {
    Entry done[kWait];
    hand_over(done, g_horizon.Flush(done));
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    g_flush = true;
    g_state.waiting = 0;
    smp::SpinUnlockIrqRestore(g_lock, f);
}

Files& KernelFilesystem() { return g_files; }

State Get() {
    const uint32_t f = smp::SpinLockIrqSave(g_lock);
    State s = g_state;
    smp::SpinUnlockIrqRestore(g_lock, f);
    return s;
}

void Format(const State& s, char* out, uint32_t size) {
    kos::sys::snprintf(out, size,
        "store=%s store_boot=%u store_written=%u store_pending=%u store_waiting=%u store_dropped=%u "
        "store_errors=%u store_segment=%u store_fill=%u store_write_us=%u store_max_write_us=%u",
        s.writer ? Name(s.status) : "off", s.boot, s.written, s.pending, s.waiting, s.dropped,
        s.write_errors, s.segment, s.segment_fill, s.last_write_us, s.max_write_us);
}

}}}  // namespace kos::process::experience
