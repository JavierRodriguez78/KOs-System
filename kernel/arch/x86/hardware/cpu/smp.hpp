// smp.hpp - multiprocessor support: CPU discovery (ACPI MADT), local APIC,
// application-processor start-up and per-CPU data.
//
// The bootstrap processor (BSP) keeps every legacy interrupt (PIC) and runs
// the kernel's own threads. Application processors (APs) receive only their
// local-APIC timer and run threads whose affinity allows it (see
// Thread::cpu_affinity), so code that was written for one CPU stays on CPU 0.
#pragma once
#ifndef KOS_ARCH_X86_HARDWARE_CPU_SMP_HPP
#define KOS_ARCH_X86_HARDWARE_CPU_SMP_HPP

#include <common/types.hpp>

namespace kos { namespace process { class Thread; } }

namespace kos {
namespace arch {
namespace x86 {
namespace smp {

    using kos::common::uint8_t;
    using kos::common::uint32_t;
    using kos::common::uint16_t;

    constexpr uint32_t kMaxCpus = 16;
    constexpr uint8_t  kLapicTimerVector = 0x40;   // AP scheduler tick
    constexpr uint8_t  kWakeVector       = 0x41;   // IPI: a thread is waiting for this CPU
    constexpr uint8_t  kMmioTlbVector    = 0x42;   // IPI: acknowledge a shared MMIO TLB invalidation
    constexpr uint8_t  kSpuriousVector   = 0xFF;
    constexpr uint32_t kTickHz = 100;              // same rate as the PIT tick

    // One per CPU. %gs points at the running CPU's entry, so `index` must stay
    // the first field (read with movl %gs:0).
    struct PerCpu {
        uint32_t index;                    // 0 = BSP
        uint32_t apic_id;
        volatile uint32_t irq_depth;       // nested hardware interrupts in progress
        kos::process::Thread* current;     // thread running on this CPU
        kos::process::Thread* release;     // thread switched away from, still on its stack
        kos::process::Thread* idle;        // this CPU's idle thread
        volatile uint32_t busy_ticks;      // timer ticks spent running a non-idle thread
        volatile uint32_t idle_ticks;      // timer ticks spent in the idle thread
        volatile uint32_t online;          // 1 once the CPU schedules threads
        uint32_t tlb_generation;           // page-table generation this CPU's TLB reflects
        // Page directory to load when the interrupt stub switches stacks (0 =
        // none): a thread switch to another program changes it there, off the
        // old thread's stack and before the new one (either may be private
        // memory of its program). Offset 40: used by interruptstubs.s.
        volatile uint32_t pending_cr3;
        // Interrupt frame of the thread being resumed, copied by the stub onto
        // its stack once that stack is mapped (0 = none). Offset 44.
        uint32_t* volatile staged_frame;
        volatile uint32_t background_ticks; // ticks spent running a background task (cpu_telemetry.hpp)
        uint32_t reserved[3];
    };
    static_assert(__builtin_offsetof(PerCpu, pending_cr3) == 40, "interruptstubs.s reads %gs:40");
    static_assert(__builtin_offsetof(PerCpu, staged_frame) == 44, "interruptstubs.s reads %gs:44");

    extern PerCpu g_cpus[kMaxCpus];
    // Bumped whenever a page mapping changes. The CPU that changes it flushes
    // its own TLB entry; the others reload CR3 before they next run a thread
    // (programs are loaded at the same address with new frames each time).
    extern volatile uint32_t g_tlb_generation;
    inline void SyncTlb(PerCpu& c) {
        const uint32_t g = __atomic_load_n(&g_tlb_generation, __ATOMIC_ACQUIRE);
        if (c.tlb_generation != g) {
            c.tlb_generation = g;
            asm volatile("mov %%cr3, %%eax; mov %%eax, %%cr3" ::: "eax", "memory");
        }
    }
    extern volatile bool g_percpu_ready;   // %gs selects a PerCpu on every online CPU

    inline uint32_t CurrentCpu() {
        if (!g_percpu_ready) return 0;
        uint32_t v;
        asm volatile("movl %%gs:0, %0" : "=r"(v));
        return v;
    }
    inline PerCpu& This() { return g_cpus[CurrentCpu()]; }

    // Discover the processors (ACPI MADT). Safe to call once paging is on.
    void Detect();
    // Install the per-CPU GDT/%gs on the BSP and wake every AP. Call from a
    // thread once the scheduler is running (it waits on timer ticks).
    void StartAps();

    uint32_t DetectedCount();               // processors listed by the firmware (>= 1)
    uint32_t OnlineCount();                 // processors scheduling threads (>= 1)
    uint16_t GsSelector(uint32_t cpu);      // selector of a CPU's PerCpu segment
    // Update the local privileged stack while interrupts are disabled.
    void SetEntryThread(const kos::process::Thread* thread);
    void LapicEoi();
    // Interrupts `cpu` (if online and not the caller) so that it looks at the
    // ready queues now instead of at its next tick.
    void SendWake(uint32_t cpu);

    // Invalidate only the kernel's reserved MMIO window (up to 16 pages).
    // BSP thread context after SMP startup, IF=1, no paging/scheduler/device
    // locks held. The caller must publish the PTE changes first and keep the
    // resource reserved and inaccessible to clients until Complete. This is
    // a synchronization primitive, not a mapper or permission to access MMIO.
    enum class MmioTlbStatus : uint8_t {
        Complete, Invalid, Unavailable, Poisoned, DeliveryFailed, Timeout
    };
    struct MmioTlbResult {
        MmioTlbStatus status;
        uint32_t epoch, expected, acknowledged;
    };
    bool CanInvalidateMmioWindow();
    MmioTlbResult InvalidateMmioWindow(uint32_t first, uint32_t pages);
    // Dedicated DPL0 ISR; no scheduler, paging, allocation or logging locks.
    void HandleMmioTlbIpi();
#ifdef KOS_RING3_SMP_TEST
    void SuppressMmioTlbAckForProbe(uint32_t cpu);
    MmioTlbResult LastMmioTlbResultForProbe();
#endif

    // ---- Measurement (#320): halted time and wake-up IPIs per CPU --------
    // Time in the idle loop's HLT, in TSC cycles, from the instruction to
    // the interrupt that ends it: measured, where busy/idle ticks only
    // sample which thread runs at each tick. Written by the CPU itself.
    struct IdleClock {
        volatile kos::common::uint64_t since = 0;    // TSC when HLT began; 0: not halted
        volatile kos::common::uint64_t halted = 0;   // cumulative cycles
        volatile uint32_t ipi_sent = 0; // wake-up IPIs this CPU sent
    };
    extern IdleClock g_idle_clock[kMaxCpus];
    inline kos::common::uint64_t ReadTsc() {
        uint32_t lo, hi;
        asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
        return ((kos::common::uint64_t)hi << 32) | lo;
    }
    // The idle threads' wait: HLT until the next interrupt, timed
    inline void IdleHalt() {
        asm volatile("cli" ::: "memory");
        g_idle_clock[CurrentCpu()].since = ReadTsc();
        asm volatile("sti; hlt" ::: "memory");   // no interrupt between sti and hlt
    }
    // Every hardware interrupt (and IPI): ends a timed halt on this CPU
    inline void NoteHardwareInterrupt() {
        if (!g_percpu_ready) return;
        IdleClock& c = g_idle_clock[CurrentCpu()];
        const kos::common::uint64_t since = c.since;
        if (since) { c.halted = c.halted + (ReadTsc() - since); c.since = 0; }
    }
    // Another CPU's cumulative halted cycles (a 64-bit value read twice)
    inline kos::common::uint64_t HaltedCycles(uint32_t cpu) {
        kos::common::uint64_t a, b;
        do { a = g_idle_clock[cpu].halted; b = g_idle_clock[cpu].halted; } while (a != b);
        return a;
    }

    // Simple spinlock that also disables interrupts on the owning CPU.
    struct SpinLock {
        volatile uint32_t value = 0;
    };
    inline uint32_t SpinLockIrqSave(SpinLock& l) {
        uint32_t flags;
        asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
        for (;;) {
            uint32_t old = 1;
            asm volatile("xchgl %0, %1" : "+r"(old), "+m"(l.value) :: "memory");
            if (old == 0) break;
            while (l.value) asm volatile("rep; nop" ::: "memory");
        }
        return flags;
    }
    // One try. False: it is taken, and interrupts are as they were
    inline bool TrySpinLockIrqSave(SpinLock& l, uint32_t& flags) {
        if (l.value) return false;
        asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
        uint32_t old = 1;
        asm volatile("xchgl %0, %1" : "+r"(old), "+m"(l.value) :: "memory");
        if (old == 0) return true;
        asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
        return false;
    }
    inline void SpinUnlockIrqRestore(SpinLock& l, uint32_t flags) {
        asm volatile("" ::: "memory");
        l.value = 0;
        asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    }

} // namespace smp
} // namespace x86
} // namespace arch
} // namespace kos

#endif
