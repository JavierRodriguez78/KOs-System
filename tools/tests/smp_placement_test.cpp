// Placement of ready threads over the CPUs (#322): kernel/include/process/placement.hpp
#include <process/placement.hpp>
#include <stdio.h>
using kos::process::placement::ChooseCpu;
using kos::process::placement::kNoLastCpu;

constexpr unsigned kFour = 0xF;

constexpr int Choose(unsigned a, unsigned b, unsigned c, unsigned d, unsigned online, int last) {
    const unsigned load[16] = {a, b, c, d};
    return ChooseCpu(load, online, last);
}

// One CPU: everything goes to it, idle or not
static_assert(Choose(0, 0, 0, 0, 1, kNoLastCpu) == 0);
static_assert(Choose(7, 0, 0, 0, 1, 0) == 0);
static_assert(Choose(0, 0, 0, 0, 0, kNoLastCpu) == -1, "no CPU online");

// Idle CPUs first; ties go to the lowest CPU other than 0
static_assert(Choose(0, 0, 0, 0, kFour, kNoLastCpu) == 1);
static_assert(Choose(1, 1, 0, 0, kFour, kNoLastCpu) == 2);
static_assert(Choose(1, 1, 1, 0, kFour, kNoLastCpu) == 3);
// CPU 0 only when it is the only idle one
static_assert(Choose(0, 1, 1, 1, kFour, kNoLastCpu) == 0);
// Four independent jobs, placed one after the other by a creator on CPU 0
// (the creator not counted): one per CPU
static_assert(Choose(0, 0, 0, 0, kFour, kNoLastCpu) == 1);
static_assert(Choose(0, 1, 0, 0, kFour, kNoLastCpu) == 2);
static_assert(Choose(0, 1, 1, 0, kFour, kNoLastCpu) == 3);
static_assert(Choose(0, 1, 1, 1, kFour, kNoLastCpu) == 0);
// ... and the next ones round-robin over the CPUs
static_assert(Choose(1, 1, 1, 1, kFour, kNoLastCpu) == 1);
static_assert(Choose(1, 2, 1, 1, kFour, kNoLastCpu) == 2);

// Locality: the last CPU if it is idle
static_assert(Choose(0, 0, 0, 0, kFour, 3) == 3);
static_assert(Choose(1, 1, 1, 0, kFour, 3) == 3);
// ... but an idle CPU beats a busy last CPU
static_assert(Choose(1, 0, 1, 1, kFour, 3) == 1);
// ... and CPU 0 is left when another CPU is idle, even if it ran there
static_assert(Choose(0, 0, 1, 1, kFour, 0) == 1);
static_assert(Choose(0, 1, 1, 1, kFour, 0) == 0);
// No CPU idle: the last CPU while it is at most one over the least loaded
static_assert(Choose(2, 1, 2, 2, kFour, 2) == 2);
static_assert(Choose(3, 1, 3, 3, kFour, 2) == 1);
static_assert(Choose(2, 2, 2, 1, kFour, 0) == 0);
static_assert(Choose(3, 2, 2, 1, kFour, 0) == 3);

// Offline CPUs are never chosen, whatever their load or locality
static_assert(Choose(1, 0, 0, 0, 0x5, kNoLastCpu) == 2);
static_assert(Choose(1, 0, 5, 0, 0x5, 1) == 0, "CPU 0 when it is the least loaded online");
static_assert(Choose(1, 0, 1, 0, 0x1, 3) == 0);
static_assert(Choose(0, 0, 0, 0, kFour, 16) == 1, "a last CPU out of range is ignored");

// Preempted threads (#323): stay unless another CPU is strictly less loaded
using kos::process::placement::ChooseCpuToRequeue;
constexpr int Requeue(unsigned a, unsigned b, unsigned c, unsigned d, unsigned online, int last) {
    const unsigned load[16] = {a, b, c, d};
    return ChooseCpuToRequeue(load, online, last);
}
static_assert(Requeue(1, 1, 1, 1, kFour, 2) == 2, "level: stay");
static_assert(Requeue(2, 3, 2, 2, kFour, 2) == 2, "no CPU less loaded than its own: stay");
static_assert(Requeue(1, 1, 2, 1, kFour, 2) == 1, "strictly less elsewhere: move, CPU 1 first");
static_assert(Requeue(1, 1, 1, 0, kFour, 2) == 3, "an idle CPU");
static_assert(Requeue(0, 1, 1, 1, kFour, 2) == 0, "CPU 0 when it alone is less loaded");
static_assert(Requeue(0, 0, 1, 1, kFour, 2) == 1, "... else not CPU 0");
static_assert(Requeue(5, 0, 0, 0, 0x1, 0) == 0, "one CPU");
static_assert(Requeue(1, 0, 1, 1, kFour, kNoLastCpu) == 1, "no last CPU: least loaded");
static_assert(Requeue(1, 2, 1, 1, 0x7, 3) == 2, "last CPU offline: least loaded");
// No bounce: 3 threads on CPU 1 (1 running + 1 ready + the preempted one)
// and 1 on CPU 2; it moves (2 > 1), then the next one on CPU 1 stays (1 vs 2)
static_assert(Requeue(1, 2, 1, 1, 0x6, 1) == 2);
static_assert(Requeue(1, 1, 2, 1, 0x6, 1) == 1);

int main() { puts("SMP placement: idle first, CPU 0 last, locality within one; requeue only to a less loaded CPU: PASS"); }
