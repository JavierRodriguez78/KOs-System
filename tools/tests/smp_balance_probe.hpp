#pragma once
// Kernel threads under the SMP regression matrix (#323, #326). Built with
// -DKOS_SMP_BALANCE_TEST=ON; run by tools/smp_balance_test.py (and
// tools/smp_matrix.py) with 1, 2 and 4 vCPUs. Every phase starts 2 x CPUs
// worker threads and reports one line on the serial port:
//
//   smp-balance: phase=P cpus=N workers=W seconds=S work=T min=A max=B
//                lost=L migrations=M per_cpu=c0/c1/... stuck=K [extra]
//
//  - burst:    compute a little, sleep one tick (woken by CPU 0's tick)
//  - ring:     a token passed round the threads; each waits blocked until
//              it holds it (BlockCurrentTaskUnless / UnblockTask)
//  - steady:   compute only, more threads than CPUs (independent loads)
//  - pinned:   explicit affinity: half the threads pinned one per CPU, the
//              rest free; extra `strays=` counts units a pinned thread did
//              on another CPU than its own (must be 0)
//  - priority: half PRIORITY_HIGH, half PRIORITY_NORMAL, all free; extra
//              `high=`/`normal=` (units per class) and each class's min/max
//  - latency:  CPUs free NORMAL spinners keep every CPU busy; a HIGH thread
//              (free) is woken every 2 ticks by a waker pinned to CPU 0,
//              which stamps the TSC before UnblockTask. Extra: `samples=`,
//              `lat_p50=`/`lat_p95=`/`lat_max=` in TSC cycles from the
//              stamp to the woken thread running, and `tsc_per_tick=` to
//              convert them
//
// After the phases one line reports recovery at exit:
//
//   smp-balance: exit cpus=N left=K idle=i0/i1/...
//
// `left` counts probe threads still alive after every phase ended and the
// zombies were reaped; `idle` is each CPU's share of idle ticks (percent)
// over the second that follows: the CPUs went back to their idle thread.
//
// Checks: `lost` counts units missing from the threads' own non-atomic
// counters against an atomic total. A thread run on two CPUs at once loses
// some: it must be 0. tools/smp_balance_test.py holds the thresholds.
#include <common/panic.hpp>
#include <lib/serial.hpp>
#include <lib/stdio.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

namespace smp_balance_probe {

namespace smp = kos::arch::x86::smp;
using kos::process::g_scheduler;

constexpr uint32_t kMaxWorkers = 8;
constexpr uint32_t kSeconds = 4;
constexpr uint32_t kNoCpu = 0xFFu;
constexpr uint32_t kMaxSamples = 256;
constexpr uint32_t kMaxProbeThreads = 64;

enum Phase : uint32_t { kBurst, kRing, kSteady, kPinned, kPriority, kLatency };

struct Worker {
    volatile uint32_t own;        // units, counted by the thread alone, not atomically
    uint32_t per_cpu[smp::kMaxCpus];
    uint32_t migrations;
    uint32_t last_cpu;
    uint32_t home;                // the CPU it is pinned to, or kNoCpu
    uint32_t strays;              // units done away from `home`
    uint32_t index;
    uint32_t tid;
    bool high;
    volatile uint32_t done;
};

Worker g_workers[kMaxWorkers];
volatile uint32_t g_total, g_stop, g_token, g_count, g_phase;

// The latency phase: the waker's stamp and signal, the waiter's samples
volatile uint32_t g_signal, g_stamp_lo, g_samples, g_waiter_tid, g_latency_done;
uint32_t g_latency[kMaxSamples];

// Every probe thread, to check that none is left at exit
uint32_t g_tids[kMaxProbeThreads];
uint32_t g_tid_count;

inline uint32_t Spin(uint32_t n) {
    uint32_t x = 0x9E3779B9u;
    for (uint32_t i = 0; i < n; ++i) x = x * 1664525u + 1013904223u;
    return x;
}

// One unit of work: read the own counter, compute, write it back. If the
// same thread ran at once on another CPU, one of the two writes is lost.
inline void Unit(Worker& w, uint32_t spin) {
    const uint32_t before = w.own;
    asm volatile("" ::"r"(Spin(spin)));
    w.own = before + 1;
    __atomic_fetch_add(&g_total, 1u, __ATOMIC_SEQ_CST);
    const uint32_t cpu = smp::CurrentCpu();
    if (cpu < smp::kMaxCpus) ++w.per_cpu[cpu];
    if (w.home != kNoCpu && cpu != w.home) ++w.strays;
    if (w.last_cpu != cpu) {
        if (w.last_cpu != kNoCpu) ++w.migrations;
        w.last_cpu = cpu;
    }
}

void Entry() {
    auto& w = *static_cast<Worker*>(g_scheduler->GetCurrentTask()->user_arg);
    const uint32_t n = g_count;
    switch (g_phase) {
    case kBurst:
        while (!g_stop) {
            Unit(w, 20000);
            g_scheduler->SleepTask(w.tid, 10);   // one tick
        }
        break;
    case kRing:
        while (!g_stop) {
            g_scheduler->BlockCurrentTaskUnless(&g_token, w.index);
            if (g_stop) break;
            if (g_token != w.index) continue;      // woken for the stop
            Unit(w, 5000);
            const uint32_t next = (w.index + 1) % n;
            g_token = next;
            g_scheduler->UnblockTask(g_workers[next].tid);
        }
        break;
    default:   // steady, pinned, priority, latency: compute only
        while (!g_stop) Unit(w, 20000);
        break;
    }
    w.done = 1;
}

// The latency phase's woken thread: one sample each time the waker's
// signal is the one it waited for (a late signal is skipped, not counted)
void WaiterEntry() {
    while (!g_stop) {
        const uint32_t want = g_signal + 1;
        g_scheduler->BlockCurrentTaskUnless(&g_signal, want);
        if (g_stop) break;
        const uint32_t now = (uint32_t)smp::ReadTsc();
        if (g_signal != want) continue;
        if (g_samples < kMaxSamples) g_latency[g_samples] = now - g_stamp_lo;
        g_samples = g_samples + 1;
    }
    g_latency_done = g_latency_done + 1;
}

// Pinned to CPU 0: every 2 ticks, stamp the TSC and wake the waiter
void WakerEntry() {
    const uint32_t self = g_scheduler->GetCurrentTask()->task_id;
    while (!g_stop) {
        g_scheduler->SleepTask(self, 20);
        if (g_stop) break;
        g_stamp_lo = (uint32_t)smp::ReadTsc();
        g_signal = g_signal + 1;
        g_scheduler->UnblockTask(g_waiter_tid);
    }
    g_latency_done = g_latency_done + 1;
}

inline void Note(uint32_t tid) {
    if (g_tid_count < kMaxProbeThreads) g_tids[g_tid_count++] = tid;
}

inline uint32_t Percentile(uint32_t* v, uint32_t n, uint32_t pct) {
    if (!n) return 0;
    for (uint32_t i = 1; i < n; ++i)   // insertion sort: at most kMaxSamples values
        for (uint32_t j = i; j > 0 && v[j - 1] > v[j]; --j) {
            const uint32_t t = v[j]; v[j] = v[j - 1]; v[j - 1] = t;
        }
    const uint32_t at = (n * pct + 99) / 100;
    return v[at ? at - 1 : 0];
}

// TSC cycles in one timer tick, over 10 ticks (fits 32 bits below ~40 GHz)
inline uint32_t TscPerTick() {
    auto& scheduler = *g_scheduler;
    const uint32_t self = scheduler.GetCurrentTask()->task_id;
    scheduler.SleepTask(self, 10);
    const uint32_t t0 = scheduler.GetCurrentTick();
    const uint32_t c0 = (uint32_t)smp::ReadTsc();
    scheduler.SleepTask(self, 100);
    const uint32_t ticks = scheduler.GetCurrentTick() - t0;
    const uint32_t c1 = (uint32_t)smp::ReadTsc();
    return ticks ? (c1 - c0) / ticks : 0;
}

inline void Run(Phase phase, const char* name) {
    auto& scheduler = *g_scheduler;
    const uint32_t self = scheduler.GetCurrentTask()->task_id;
    const uint32_t cpus = smp::OnlineCount();
    const uint32_t n = phase == kLatency ? (cpus > kMaxWorkers ? kMaxWorkers : cpus)
                                         : (cpus * 2 > kMaxWorkers ? kMaxWorkers : cpus * 2);
    g_count = n;
    g_phase = phase;
    g_stop = 0;
    g_total = 0;
    g_token = 0;
    g_signal = 0;
    g_samples = 0;
    g_latency_done = 0;
    for (uint32_t i = 0; i < n; ++i) {
        g_workers[i] = {};
        g_workers[i].index = i;
        g_workers[i].last_cpu = kNoCpu;
        g_workers[i].home = phase == kPinned && i < n / 2 ? i % cpus : kNoCpu;
        g_workers[i].high = phase == kPriority && i % 2 == 0;
    }
    // Created suspended, then started together: the ring needs every tid
    kos::process::Thread* threads[kMaxWorkers] = {};
    for (uint32_t i = 0; i < n; ++i) {
        const auto& w = g_workers[i];
        threads[i] = scheduler.CreateTask((void*)&Entry, 8192,
                                          w.high ? kos::process::PRIORITY_HIGH : kos::process::PRIORITY_NORMAL,
                                          "smp-balance", &g_workers[i],
                                          w.home != kNoCpu ? (int32_t)w.home : kos::process::affinity::kAny, false);
        KASSERT(threads[i]);
        g_workers[i].tid = threads[i]->task_id;
        Note(g_workers[i].tid);
    }
    uint32_t waker = 0;
    if (phase == kLatency) {
        auto* waiter = scheduler.CreateTask((void*)&WaiterEntry, 8192, kos::process::PRIORITY_HIGH, "smp-wait",
                                            nullptr, kos::process::affinity::kAny, false);
        // Explicit CPU 0: the wake-up comes from the CPU that takes the
        // legacy IRQs, as an input event does
        auto* wk = scheduler.CreateTask((void*)&WakerEntry, 8192, kos::process::PRIORITY_NORMAL, "smp-wake",
                                        nullptr, kos::process::affinity::kCpu0, false);
        KASSERT(waiter && wk);
        g_waiter_tid = waiter->task_id;
        waker = wk->task_id;
        Note(g_waiter_tid);
        Note(waker);
    }
    for (uint32_t i = 0; i < n; ++i) scheduler.ResumeTask(g_workers[i].tid);
    if (phase == kLatency) {
        scheduler.ResumeTask(g_waiter_tid);
        scheduler.ResumeTask(waker);
    }
    const uint32_t start = scheduler.GetCurrentTick();
    scheduler.SleepTask(self, kSeconds * 1000);
    g_stop = 1;
    for (uint32_t i = 0; i < n; ++i) scheduler.UnblockTask(g_workers[i].tid);
    uint32_t stuck = n + (phase == kLatency ? 2 : 0);
    for (uint32_t wait = 0; wait < 300 && stuck; ++wait) {
        scheduler.SleepTask(self, 10);
        stuck = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (!g_workers[i].done) { ++stuck; scheduler.UnblockTask(g_workers[i].tid); }
        }
        if (phase == kLatency && g_latency_done < 2) {
            stuck += 2 - g_latency_done;
            scheduler.UnblockTask(g_waiter_tid);
        }
    }
    const uint32_t ticks = scheduler.GetCurrentTick() - start;
    scheduler.ReapZombies();
    uint32_t sum = 0, min = 0xFFFFFFFFu, max = 0, migrations = 0, strays = 0, per_cpu[smp::kMaxCpus] = {};
    uint32_t cls[2] = {}, cls_min[2] = {0xFFFFFFFFu, 0xFFFFFFFFu}, cls_max[2] = {};
    for (uint32_t i = 0; i < n; ++i) {
        const auto& w = g_workers[i];
        sum += w.own;
        if (w.own < min) min = w.own;
        if (w.own > max) max = w.own;
        migrations += w.migrations;
        strays += w.strays;
        const uint32_t k = w.high ? 0 : 1;
        cls[k] += w.own;
        if (w.own < cls_min[k]) cls_min[k] = w.own;
        if (w.own > cls_max[k]) cls_max[k] = w.own;
        for (uint32_t c = 0; c < cpus && c < smp::kMaxCpus; ++c) per_cpu[c] += w.per_cpu[c];
    }
    char line[300];
    int at = kos::sys::snprintf(line, sizeof(line),
        "smp-balance: phase=%s cpus=%u workers=%u seconds=%u work=%u min=%u max=%u lost=%u migrations=%u per_cpu=",
        name, cpus, n, ticks / 100, g_total, min, max, g_total - sum, migrations);
    for (uint32_t c = 0; c < cpus && at > 0 && at < (int)sizeof(line) - 16; ++c)
        at += kos::sys::snprintf(line + at, sizeof(line) - at, c ? "/%u" : "%u", per_cpu[c]);
    if (at > 0 && at < (int)sizeof(line) - 16) at += kos::sys::snprintf(line + at, sizeof(line) - at, " stuck=%u", stuck);
    if (phase == kPinned && at > 0 && at < (int)sizeof(line) - 24)
        at += kos::sys::snprintf(line + at, sizeof(line) - at, " strays=%u", strays);
    if (phase == kPriority && at > 0 && at < (int)sizeof(line) - 100)
        at += kos::sys::snprintf(line + at, sizeof(line) - at,
                                 " high=%u normal=%u high_min=%u high_max=%u normal_min=%u normal_max=%u",
                                 cls[0], cls[1], cls_min[0], cls_max[0], cls_min[1], cls_max[1]);
    if (phase == kLatency && at > 0 && at < (int)sizeof(line) - 100) {
        const uint32_t count = g_samples < kMaxSamples ? g_samples : kMaxSamples;
        const uint32_t p50 = Percentile(g_latency, count, 50);
        const uint32_t p95 = Percentile(g_latency, count, 95);
        const uint32_t top = count ? g_latency[count - 1] : 0;
        at += kos::sys::snprintf(line + at, sizeof(line) - at, " samples=%u lat_p50=%u lat_p95=%u lat_max=%u tsc_per_tick=%u",
                                 count, p50, p95, top, TscPerTick());
    }
    if (at > 0 && at < (int)sizeof(line) - 2) kos::sys::snprintf(line + at, sizeof(line) - at, "\n");
    kos::lib::serial_write(line);
}

// Recovery at exit: no probe thread left, and every CPU back to its idle
// thread for most of the next second
inline void Exit() {
    auto& scheduler = *g_scheduler;
    const uint32_t self = scheduler.GetCurrentTask()->task_id;
    const uint32_t cpus = smp::OnlineCount();
    scheduler.SleepTask(self, 50);
    scheduler.ReapZombies();
    uint32_t left = 0;
    for (uint32_t i = 0; i < g_tid_count; ++i)
        if (scheduler.IsAlive(g_tids[i])) ++left;
    uint32_t busy0[smp::kMaxCpus] = {}, idle0[smp::kMaxCpus] = {};
    for (uint32_t c = 0; c < cpus && c < smp::kMaxCpus; ++c) {
        busy0[c] = smp::g_cpus[c].busy_ticks;
        idle0[c] = smp::g_cpus[c].idle_ticks;
    }
    scheduler.SleepTask(self, 1000);
    char line[160];
    int at = kos::sys::snprintf(line, sizeof(line), "smp-balance: exit cpus=%u left=%u idle=", cpus, left);
    for (uint32_t c = 0; c < cpus && c < smp::kMaxCpus && at > 0 && at < (int)sizeof(line) - 8; ++c) {
        const uint32_t busy = smp::g_cpus[c].busy_ticks - busy0[c];
        const uint32_t idle = smp::g_cpus[c].idle_ticks - idle0[c];
        const uint32_t pct = busy + idle ? idle * 100 / (busy + idle) : 0;
        at += kos::sys::snprintf(line + at, sizeof(line) - at, c ? "/%u" : "%u", pct);
    }
    if (at > 0 && at < (int)sizeof(line) - 2) kos::sys::snprintf(line + at, sizeof(line) - at, "\n");
    kos::lib::serial_write(line);
}

inline void RunAll() {
    kos::lib::serial_write("smp-balance: start\n");
    g_tid_count = 0;
    Run(kBurst, "burst");
    Run(kRing, "ring");
    Run(kSteady, "steady");
    Run(kPinned, "pinned");
    Run(kPriority, "priority");
    Run(kLatency, "latency");
    Exit();
    kos::lib::serial_write("smp-balance: done\n");
}

}  // namespace smp_balance_probe
