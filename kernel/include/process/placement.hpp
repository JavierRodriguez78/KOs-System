#ifndef KOS_PROCESS_PLACEMENT_HPP
#define KOS_PROCESS_PLACEMENT_HPP

// Where a thread that becomes ready should run (#322). Pure and
// deterministic: the scheduler gives it each online CPU's load, under its
// lock, and tools/tests/smp_placement_test.cpp checks it on the host.
//
// Load of a CPU: 1 if it runs a thread other than its idle thread (the
// thread that asks is not counted: it creates the work and then waits),
// plus the ready threads that will run there (pinned to it, or placed on
// it earlier).
//
// The rule:
//  1. An idle CPU (load 0). The CPU the thread last ran on if that one is
//     idle (its cache is warm), else the lowest-numbered idle CPU other
//     than CPU 0. CPU 0 takes every legacy IRQ and the kernel's CPU 0
//     services: it is chosen only when no other CPU is idle.
//  2. No CPU idle: the least loaded, same order on ties (CPU 1 first,
//     CPU 0 last). The CPU the thread last ran on is kept while its load
//     is at most one more than that minimum: locality is worth a short wait.
//
// Placement chooses where a thread waits and which CPU gets the wake-up
// IPI. It never moves a pinned thread, nor one that runs.

#include <common/types.hpp>

namespace kos {
namespace process {
namespace placement {

constexpr kos::common::uint32_t kMaxCpus = 16;
// The thread has not run yet: no locality to keep
constexpr kos::common::int32_t kNoLastCpu = -1;

// `online` is a bit mask of the CPUs that may be chosen; `load` has one
// entry per CPU (entries of CPUs not in the mask are ignored). Returns the
// chosen CPU, or -1 when the mask is empty.
constexpr kos::common::int32_t ChooseCpu(const kos::common::uint32_t* load,
                                         kos::common::uint32_t online,
                                         kos::common::int32_t last_cpu) {
    kos::common::int32_t best = -1;
    // CPU 1, 2, ... first, CPU 0 last: ties never go to CPU 0
    for (kos::common::uint32_t i = 1; i <= kMaxCpus; ++i) {
        const kos::common::uint32_t cpu = i % kMaxCpus;
        if (!(online & (1u << cpu))) continue;
        if (best < 0 || load[cpu] < load[best]) best = (kos::common::int32_t)cpu;
    }
    if (best < 0) return -1;
    const bool has_last = last_cpu >= 0 && last_cpu < (kos::common::int32_t)kMaxCpus &&
                          (online & (1u << last_cpu));
    if (!has_last) return best;
    if (load[best] == 0) {
        // An idle CPU exists: the last one if it is idle too, unless that is
        // CPU 0 and another CPU is idle
        if (load[last_cpu] == 0 && (last_cpu != 0 || best == 0)) return last_cpu;
        return best;
    }
    return load[last_cpu] <= load[best] + 1 ? last_cpu : best;
}

// A thread preempted at the end of its slice, ready again (#323): it stays
// on `last_cpu` unless another CPU is strictly less loaded (its own load not
// counted). After a move the loads are level, so it does not bounce back.
// Same order on ties: CPU 1 first, CPU 0 last.
constexpr kos::common::int32_t ChooseCpuToRequeue(const kos::common::uint32_t* load,
                                                  kos::common::uint32_t online,
                                                  kos::common::int32_t last_cpu) {
    kos::common::int32_t best = -1;
    for (kos::common::uint32_t i = 1; i <= kMaxCpus; ++i) {
        const kos::common::uint32_t cpu = i % kMaxCpus;
        if (!(online & (1u << cpu))) continue;
        if (best < 0 || load[cpu] < load[best]) best = (kos::common::int32_t)cpu;
    }
    if (best < 0) return -1;
    if (last_cpu < 0 || last_cpu >= (kos::common::int32_t)kMaxCpus || !(online & (1u << last_cpu)))
        return best;
    return load[best] < load[last_cpu] ? best : last_cpu;
}

}  // namespace placement
}  // namespace process
}  // namespace kos

#endif
