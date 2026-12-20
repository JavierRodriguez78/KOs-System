// CPU and desktop telemetry (#80): the sampler thread, the input latency
// record and the controlled background load (`cpuload`).
// kernel/docs/cpu_telemetry.md describes the samples.
#include <process/cpu_telemetry.hpp>
#include <common/hot.hpp>
#include <process/scheduler.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/pmm.hpp>
#include <net/netstack.hpp>
#include <lib/stdio.hpp>
#include <lib/serial.hpp>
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
volatile uint64_t g_load_start_us = 0, g_load_end_us = 0;
volatile uint32_t g_load_burst_us = 0;               // 0: without rests
volatile uint64_t g_stream_end_us = 0;
bool g_started = false;

Counters read_counters() {
    Counters c;
    c.now_us = NowUs();
    for (uint32_t i = 0; i < smp::kMaxCpus; ++i) {
        const smp::PerCpu& p = smp::g_cpus[i];
        if (!p.online) continue;
        ++c.cpus;
        c.busy_ticks += p.busy_ticks;
        c.idle_ticks += p.idle_ticks;
        c.background_ticks += p.background_ticks;
    }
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
        if (NowUs() < g_stream_end_us) {
            char line[384];
            Format(s, line, sizeof line);
            kos::lib::serial_write("cpustat: "); kos::lib::serial_write(line); kos::lib::serial_write("\n");
        }
    }
}

// A load in bursts works for this long and then rests for as long. All its
// workers count from the load's start, so they rest together.
__attribute__((noinline)) void rest_between_bursts(uint32_t burst_us) {
    const uint64_t now = NowUs(), end = g_load_end_us;
    const uint32_t phase = (uint32_t)((now - g_load_start_us) % (2ull * burst_us));
    if (phase < burst_us || now >= end) return;
    uint64_t left = 2ull * burst_us - phase;
    if (left > end - now) left = end - now;
    SchedulerAPI::SleepThread((uint32_t)((left + 999) / 1000));
}

// One worker of `cpuload`: fixed chunks of integer work until the load's
// end. A background worker reports each chunk as one unit.
KOS_IN_ONE_PAGE(256)
void load_entry() {
    const bool background = g_scheduler->GetCurrentTask()->background;
    uint32_t x = 0x9E3779B9u ^ (uint32_t)NowUs();
    while (NowUs() < g_load_end_us) {
        if (g_load_burst_us) rest_between_bursts(g_load_burst_us);
        for (uint32_t i = 0; i < 20000; ++i) x = x * 1664525u + 1013904223u;
        asm volatile("" :: "r"(x));                     // keep the work
        if (background) AddBackgroundWork(1);
    }
}

}  // namespace

uint64_t NowUs() { return kos::net::stack::NowUs(); }

void Start() {
    if (g_started || !g_scheduler) return;
    kos::net::stack::EnsureClock();
    // High priority on CPU 0: a background load must not starve the
    // measurement of itself. Its cost is in every sample (cost_us).
    if (g_scheduler->CreateTask((void*)&sampler_entry, 8192, PRIORITY_HIGH, "cpu-telemetry", nullptr, 0)) {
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
    g_stream_end_us = seconds ? NowUs() + (uint64_t)seconds * 1000000u : 0;
}

uint32_t Copy(Sample* out, uint32_t max) {
    const uint32_t f = smp::SpinLockIrqSave(g_history_lock);
    const uint32_t have = g_next < kHistory ? g_next : kHistory;
    const uint32_t n = max < have ? max : have;
    for (uint32_t i = 0; i < n; ++i) out[i] = g_history[(g_next - n + i) % kHistory];
    smp::SpinUnlockIrqRestore(g_history_lock, f);
    return n;
}

static void fmt_value(char* out, uint32_t size, uint32_t v) {
    if (v == kNone) kos::sys::snprintf(out, size, "-");
    else kos::sys::snprintf(out, size, "%u", v);
}

static void fmt_permille(char* out, uint32_t size, uint32_t v) {
    if (v == kNone) kos::sys::snprintf(out, size, "-");
    else kos::sys::snprintf(out, size, "%u.%u", v / 10, v % 10);
}

void Format(const Sample& s, char* out, uint32_t size) {
    char cpu[12], bg[12], p50[12], p95[12], mx[12], quota[12], frame[12];
    fmt_permille(cpu, sizeof cpu, s.cpu_permille);
    fmt_permille(bg, sizeof bg, s.background_permille);
    fmt_value(p50, sizeof p50, s.input_p50_us);
    fmt_value(p95, sizeof p95, s.input_p95_us);
    fmt_value(mx, sizeof mx, s.input_max_us);
    fmt_value(frame, sizeof frame, s.frame_us);
    if (s.quota_permille < 0) kos::sys::snprintf(quota, sizeof quota, "none");
    else fmt_permille(quota, sizeof quota, (uint32_t)s.quota_permille);
    kos::sys::snprintf(out, size,
        "seq=%u window_us=%u complete=%u cpus=%u ticks=%u cpu_pct=%s ready=%u input=%u p50_us=%s p95_us=%s "
        "max_us=%s dropped=%u frames=%u frame_us=%s ram_free_kib=%u ram_total_kib=%u bg_ticks=%u bg_pct=%s bg_units=%u quota=%s cost_us=%u",
        s.seq, s.window_us, (uint32_t)s.complete, s.cpus, s.ticks, cpu, s.ready_tasks, s.input_events, p50, p95,
        mx, s.input_dropped, s.frames, frame, s.ram_free_kib, s.ram_total_kib, s.background_ticks, bg, s.background_units, quota,
        s.cost_us);
}

uint32_t StartLoad(uint32_t threads, uint32_t seconds, bool background, uint32_t burst_s) {
    if (!g_scheduler || threads == 0 || seconds == 0) return 0;
    if (threads > 16) threads = 16;
    if (seconds > 3600) seconds = 3600;
    kos::net::stack::EnsureClock();
    g_load_burst_us = (burst_s > 600 ? 600 : burst_s) * 1000000u;
    g_load_start_us = NowUs();
    g_load_end_us = g_load_start_us + (uint64_t)seconds * 1000000u;
    const uint32_t cpus = smp::OnlineCount();
    uint32_t started = 0;
    for (uint32_t i = 0; i < threads; ++i) {
        // Created stopped, marked (or not) as background, then started
        Thread* t = g_scheduler->CreateTask((void*)&load_entry, 8192, PRIORITY_NORMAL, "cpuload", nullptr,
                                            (int32_t)(i % (cpus ? cpus : 1)), false);
        if (!t) break;
        t->background = background;
        if (g_scheduler->ResumeTask(t->task_id)) ++started;
    }
    return started;
}

}}}  // namespace kos::process::telemetry
