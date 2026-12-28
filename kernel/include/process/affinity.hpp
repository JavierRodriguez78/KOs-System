#ifndef KOS_PROCESS_AFFINITY_HPP
#define KOS_PROCESS_AFFINITY_HPP

// Where a new thread may run (#321). Every place that creates a thread
// states it: there is no default. kernel/docs/smp-affinity.md lists every
// creation path, its affinity and the reason.
//
//  - Explicit: a CPU index, chosen by the caller for a reason it states
//    (the CPU's own idle thread, a worker per CPU, a measurement). It is
//    kept as given: placement (#322) never moves such a thread.
//  - Automatic: kAny. Any online CPU; the scheduler places it.
//  - CPU 0 service: kCpu0. Threads of the kernel's single-CPU subsystems:
//    the PIC delivers every legacy IRQ to CPU 0, and the terminals, FAT32
//    and ATA, the window manager and the network stack protect their data
//    by disabling interrupts, which does not stop another CPU. A thread
//    with another affinity that needs one of them takes Cpu0Scope
//    (cpu0.hpp) for the length of the call.
//  - Inherited: worker threads of a legacy program (kos_thread_create)
//    take the CPU the program asks for, or kAny; Ring 3 workers are started
//    with an explicit CPU by the kernel command that starts them.
//
// Ring 3 threads are always pinned to one CPU (#107: uaccess copies rely on
// it), so for them "automatic" can only mean choosing that CPU at start:
// kPlaceAtStart (#322), for programs whose syscalls are all safe on any CPU
// (kernel/docs/smp-affinity.md lists them). The thread keeps that CPU for
// its whole life.

#include <common/types.hpp>

namespace kos {
namespace process {
namespace affinity {

constexpr kos::common::int32_t kAny = -1;
constexpr kos::common::int32_t kCpu0 = 0;
// UserElf::Start / Scheduler::CreateUserTask: least loaded CPU at start
constexpr kos::common::uint32_t kPlaceAtStart = 0xFFFFFFFFu;
// Same, and the program may then move between CPUs (#324): only when it is
// switched out in user mode, never inside a syscall. Opt-in, for programs
// whose syscalls are all safe on any CPU (kernel/docs/smp.md#ring-3-migration).
constexpr kos::common::uint32_t kMigrate = 0xFFFFFFFEu;

}  // namespace affinity
}  // namespace process
}  // namespace kos

#endif
