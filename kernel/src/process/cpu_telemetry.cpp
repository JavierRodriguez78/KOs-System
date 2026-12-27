// CPU and desktop telemetry (#80): the sampler thread, the input latency
// record and the controlled background load (`cpuload`).
// kernel/docs/cpu_telemetry.md describes the samples.
#include <process/affinity.hpp>
#include <process/cpu_telemetry.hpp>
#include <common/hot.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/pmm.hpp>
#include <net/netstack.hpp>
#include <lib/stdio.hpp>
#include <lib/serial.hpp>
#include <lib/cpu_sample_snapshot.hpp>
#include <kos/cpustat_format.h>
#include <kos/sched_stats_format.h>
#include <console/logger.hpp>

namespace smp = kos::arch::x86::smp;
using kos::console::Logger;

namespace kos { namespace process { namespace telemetry {

namespace {

// Latencies of the window in progress: written by the desktop, taken by the
// sampler. Both run on CPU 0; the lock also keeps an interrupt out.
smp::SpinLock g_input_lock;
uint32_t g_latency[kMaxLatencies];
uint32_t g_kept = 0, g_events = 0, g_max = 0;

// Frames of the active window, cumulative: written by programs on any CPU
smp::SpinLock g_frame_lock;
uint32_t g_frames = 0, g_frame_time_us = 0;
uint64_t g_last_frame_us = 0;

// Samples kept, newest at g_history[(g_next - 1) % kHistory]
smp::SpinLock g_history_lock;
Sample g_history[kHistory];
uint32_t g_next = 0;

volatile uint32_t g_background_units = 0;
smp::SpinLock g_stream_lock;
uint64_t g_stream_end_us = 0;
bool g_started = false;

Counters read_counters() {
    Counters c;
    c.now_us = NowUs();
    if (g_scheduler) g_scheduler->ReadCpuTelemetryCounters(c);
    c.background_units = __atomic_load_n(&g_background_units, __ATOMIC_RELAXED);
    const uint32_t f = smp::SpinLockIrqSave(g_frame_lock);
    c.frames = g_frames;
    c.frame_time_us = g_frame_time_us;
    c.last_frame_us = g_last_frame_us;
    smp::SpinUnlockIrqRestore(g_frame_lock, f);
    return c;
}

void sampler_entry() {
    Counters prev{};
    uint32_t seq = 0;
    uint64_t deadline = NowUs() + kWindowUs;
    static uint32_t latencies[kMaxLatencies];
    for (;;) {
        // Sleep to the window's end (10 ms ticks): each window is measured
        // with the clock, so a late wake-up makes a longer window, not a wrong one
        const uint64_t now = NowUs();
        if (deadline > now) SchedulerAPI::SleepThread((uint32_t)((deadline - now + 999) / 1000));
        deadline += kWindowUs;
        if (deadline < NowUs()) deadline = NowUs() + kWindowUs;   // fell far behind: start again

        if (g_scheduler) g_scheduler->ExpireCpuLoads();
        const uint64_t t0 = NowUs();
        const Counters cur = read_counters();
        uint32_t kept, events, max;
        {
            const uint32_t f = smp::SpinLockIrqSave(g_input_lock);
            kept = g_kept;
            events = g_events;
            max = g_max;
            for (uint32_t i = 0; i < kept; ++i) latencies[i] = g_latency[i];
            g_kept = g_events = g_max = 0;
            smp::SpinUnlockIrqRestore(g_input_lock, f);
        }
        Sample s;
        Build(prev, cur, latencies, kept, events, max, s);
        s.seq = ++seq;
        s.ready_tasks = g_scheduler ? g_scheduler->CountReadyTasks() : 0;
        if (g_scheduler) {                              // the background quota in force (#78)
            uint32_t q, left, expired;
            g_scheduler->GetBackgroundQuota(q, left, expired);
            s.quota_permille = (int32_t)q;
        }
        s.ram_total_kib = memory::PMM::TotalFrames() * 4u;
        s.ram_free_kib = memory::PMM::FreeFrames() * 4u;
        s.cost_us = (uint32_t)(NowUs() - t0);
        prev = cur;

        const uint32_t f = smp::SpinLockIrqSave(g_history_lock);
        g_history[g_next % kHistory] = s;
        ++g_next;
        smp::SpinUnlockIrqRestore(g_history_lock, f);
        const uint32_t g = smp::SpinLockIrqSave(g_stream_lock);
        const bool recording = NowUs() < g_stream_end_us;
        smp::SpinUnlockIrqRestore(g_stream_lock, g);
        if (recording) {
            const auto snapshot = kos::lib::MakeCpuSample(s, seq < kHistory ? seq : kHistory);
            // The explicit low-disturbance recorder retains aggregate serial
            // samples only. Interactive presentation is in the Ring 3 ELF.
            kos_cpustat_render(&snapshot, 0, [](const char* line, unsigned, void*) -> int {
                kos::lib::serial_write(line); return 1;
            }, nullptr);
            // and the scheduler's counters per CPU (#320), cumulative: a
            // measurement takes the difference between two seconds
            static kos_sched_stats_t sched;    // this thread only
            if (g_scheduler) {
                g_scheduler->ReadSchedStats(sched);
                kos_sched_stats_render(&sched, [](const char* line, unsigned, void*) -> int {
                    kos::lib::serial_write(line); return 1;
                }, nullptr);
            }
        }
    }
}

}  // namespace

uint64_t NowUs() { return kos::net::stack::NowUs(); }

void Start() {
    if (g_started || !g_scheduler) return;
    kos::net::stack::EnsureClock();
    // High priority on CPU 0: a background load must not starve the
    // measurement of itself. Its cost is in every sample (cost_us).
    if (g_scheduler->CreateTask((void*)&sampler_entry, 8192, PRIORITY_HIGH, "cpu-telemetry", nullptr, affinity::kCpu0)) {
        g_started = true;
        Logger::Log("CPU telemetry: one sample a second (cpustat)");
    }
}

void RecordInputLatency(uint32_t us) {
    const uint32_t f = smp::SpinLockIrqSave(g_input_lock);
    if (g_kept < kMaxLatencies) g_latency[g_kept++] = us;
    ++g_events;
    if (us > g_max) g_max = us;
    smp::SpinUnlockIrqRestore(g_input_lock, f);
}

void AddBackgroundWork(uint32_t units) {
    __atomic_fetch_add(&g_background_units, units, __ATOMIC_RELAXED);
}

void RecordFrame(uint32_t us) {
    const uint32_t f = smp::SpinLockIrqSave(g_frame_lock);
    ++g_frames;
    g_frame_time_us += us;
    g_last_frame_us = NowUs();
    smp::SpinUnlockIrqRestore(g_frame_lock, f);
}

void Stream(uint32_t seconds) {
    uint32_t f = smp::SpinLockIrqSave(g_stream_lock);
    g_stream_end_us = seconds ? NowUs() + (uint64_t)seconds * 1000000u : 0;
    smp::SpinUnlockIrqRestore(g_stream_lock, f);
}

uint32_t Copy(Sample* out, uint32_t max) {
    const uint32_t f = smp::SpinLockIrqSave(g_history_lock);
    const uint32_t have = g_next < kHistory ? g_next : kHistory;
    const uint32_t n = max < have ? max : have;
    for (uint32_t i = 0; i < n; ++i) out[i] = g_history[(g_next - n + i) % kHistory];
    smp::SpinUnlockIrqRestore(g_history_lock, f);
    return n;
}

bool Read(uint32_t seq, Sample& out, uint32_t& count) {
    const uint32_t f = smp::SpinLockIrqSave(g_history_lock);
    count = g_next < kHistory ? g_next : kHistory;
    bool found = false;
    for (uint32_t i=0; i<count; ++i) {
        const auto& sample = g_history[(g_next-1-i)%kHistory];
        if (!seq || sample.seq == seq) { out = sample; found = true; break; }
    }
    smp::SpinUnlockIrqRestore(g_history_lock, f);
    return found;
}

}}}  // namespace kos::process::telemetry
