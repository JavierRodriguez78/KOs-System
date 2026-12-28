#pragma once
// Free kernel threads under bursts, blocking and wake-ups (#323). Built with
// -DKOS_SMP_BALANCE_TEST=ON; run by tools/smp_balance_test.py with 1 and 4
// vCPUs. Every phase starts 2 x CPUs threads that may run on any CPU and
// reports one line on the serial port:
//
//   smp-balance: phase=P cpus=N workers=W seconds=S work=T min=A max=B
//                lost=L migrations=M per_cpu=c0/c1/... stuck=K
//
//  - burst: compute a little, sleep one tick (woken by CPU 0's tick)
//  - ring:  a token passed round the threads; each waits blocked until it
//           holds it (BlockCurrentTaskUnless / UnblockTask)
//  - steady: compute only, more threads than CPUs
//
// Checks: `lost` counts units missing from the threads' own non-atomic
// counters against an atomic total. A thread run on two CPUs at once loses
// some: it must be 0. No thread starves (min > 0, and min >= max / 4 when
// the work is shared), every online CPU made progress in burst and steady,
// and every thread ended (stuck = 0). `migrations` (a thread seen on
// another CPU than at its last unit) is reported per thread and second for
// the trace: the test bounds it.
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

enum Phase : uint32_t { kBurst, kRing, kSteady };

struct Worker {
    volatile uint32_t own;        // units, counted by the thread alone, not atomically
    uint32_t per_cpu[smp::kMaxCpus];
    uint32_t migrations;
    uint32_t last_cpu;
    uint32_t index;
    uint32_t tid;
    volatile uint32_t done;
};

Worker g_workers[kMaxWorkers];
volatile uint32_t g_total, g_stop, g_token, g_count, g_phase;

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
    if (w.last_cpu != cpu) {
        if (w.last_cpu != 0xFFu) ++w.migrations;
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
    default:
        while (!g_stop) Unit(w, 20000);
        break;
    }
    w.done = 1;
}

inline void Run(Phase phase, const char* name) {
    auto& scheduler = *g_scheduler;
    const uint32_t cpus = smp::OnlineCount();
    const uint32_t n = cpus * 2 > kMaxWorkers ? kMaxWorkers : cpus * 2;
    g_count = n;
    g_phase = phase;
    g_stop = 0;
    g_total = 0;
    g_token = 0;
    for (uint32_t i = 0; i < n; ++i) {
        g_workers[i] = {};
        g_workers[i].index = i;
        g_workers[i].last_cpu = 0xFFu;
    }
    // Created suspended, then started together: the ring needs every tid
    kos::process::Thread* threads[kMaxWorkers] = {};
    for (uint32_t i = 0; i < n; ++i) {
        threads[i] = scheduler.CreateTask((void*)&Entry, 8192, kos::process::PRIORITY_NORMAL, "smp-balance",
                                          &g_workers[i], kos::process::affinity::kAny, false);
        KASSERT(threads[i]);
        g_workers[i].tid = threads[i]->task_id;
    }
    for (uint32_t i = 0; i < n; ++i) scheduler.ResumeTask(g_workers[i].tid);
    const uint32_t start = scheduler.GetCurrentTick();
    scheduler.SleepTask(scheduler.GetCurrentTask()->task_id, kSeconds * 1000);
    g_stop = 1;
    for (uint32_t i = 0; i < n; ++i) scheduler.UnblockTask(g_workers[i].tid);
    uint32_t stuck = n;
    for (uint32_t wait = 0; wait < 300 && stuck; ++wait) {
        scheduler.SleepTask(scheduler.GetCurrentTask()->task_id, 10);
        stuck = 0;
        for (uint32_t i = 0; i < n; ++i) {
            if (!g_workers[i].done) { ++stuck; scheduler.UnblockTask(g_workers[i].tid); }
        }
    }
    const uint32_t ticks = scheduler.GetCurrentTick() - start;
    scheduler.ReapZombies();
    uint32_t sum = 0, min = 0xFFFFFFFFu, max = 0, migrations = 0, per_cpu[smp::kMaxCpus] = {};
    for (uint32_t i = 0; i < n; ++i) {
        const auto& w = g_workers[i];
        sum += w.own;
        if (w.own < min) min = w.own;
        if (w.own > max) max = w.own;
        migrations += w.migrations;
        for (uint32_t c = 0; c < cpus && c < smp::kMaxCpus; ++c) per_cpu[c] += w.per_cpu[c];
    }
    char line[200];
    int at = kos::sys::snprintf(line, sizeof(line),
        "smp-balance: phase=%s cpus=%u workers=%u seconds=%u work=%u min=%u max=%u lost=%u migrations=%u per_cpu=",
        name, cpus, n, ticks / 100, g_total, min, max, g_total - sum, migrations);
    for (uint32_t c = 0; c < cpus && at > 0 && at < (int)sizeof(line) - 16; ++c)
        at += kos::sys::snprintf(line + at, sizeof(line) - at, c ? "/%u" : "%u", per_cpu[c]);
    if (at > 0 && at < (int)sizeof(line) - 16) kos::sys::snprintf(line + at, sizeof(line) - at, " stuck=%u\n", stuck);
    kos::lib::serial_write(line);
}

inline void RunAll() {
    kos::lib::serial_write("smp-balance: start\n");
    Run(kBurst, "burst");
    Run(kRing, "ring");
    Run(kSteady, "steady");
    kos::lib::serial_write("smp-balance: done\n");
}

}  // namespace smp_balance_probe
