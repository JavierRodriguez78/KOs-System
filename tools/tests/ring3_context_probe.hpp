#pragma once
#include <arch/x86/memory/tss.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <memory/paging.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_context_begin[], kos_ring3_context_end[];

static void RunRing3ContextProbe() {
    namespace ts = kos::arch::x86::tss;
    using namespace kos::memory;
    using namespace kos::process;
    auto& scheduler = *g_scheduler;
    const auto initial_spaces = AddressSpace::Count();
    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t stack = code + 2 * PAGE_SIZE;  // leave a guard below stack
    constexpr uint32_t top = stack + PAGE_SIZE;
    constexpr uint32_t failure = 0xBAD0101;
    const auto size = (uint32_t)kos_ring3_context_end - (uint32_t)kos_ring3_context_begin;
    KASSERT(size > 0 && size < PAGE_SIZE);
    const auto pd = AddressSpace::CreateUser();
    KASSERT(pd && AddressSpace::MapUserPages(pd, code, 1, false));
    KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
    KASSERT(AddressSpace::InitializeUserPage(pd, code, kos_ring3_context_begin, size));
    KASSERT(!scheduler.CreateUserTask(pd, stack, top, "invalid writable entry", false, affinity::kCpu0));
    KASSERT(!scheduler.CreateUserTask(pd, code, stack, "invalid unmapped stack", false, affinity::kCpu0));
    KASSERT(!scheduler.CreateUserTask(pd, code, top - 1, "invalid unaligned stack", false, affinity::kCpu0));
    KASSERT(AddressSpace::EffectiveFlags(pd, stack - PAGE_SIZE) == 0);

    const auto tid = scheduler.CreateUserTask(pd, code, top, "ring3-context", false, affinity::kCpu0);
    auto* task = scheduler.FindTask(tid);
    KASSERT(task && task->EntryStackTop() != 0);
    KASSERT(!scheduler.CreateUserTask(pd, code, top, "invalid second owner", false, affinity::kCpu0));
    KASSERT(!AddressSpace::MapUserPages(pd, stack + PAGE_SIZE, 1, true));
    KASSERT(!AddressSpace::InitializeUserPage(pd, code, kos_ring3_context_begin, size));

    // Stay on a different Ring 0 thread while the user code is repeatedly
    // scheduled by PIT IRQ0. Its live x87 value differs from the user's.
    uint32_t previous = 0;
    for (unsigned sample = 0; sample < 3; ++sample) {
        uint32_t saved = 99;
        asm volatile("fldz" ::: "memory");
        SchedulerAPI::SleepThread(350);
        asm volatile("fistpl %0" : "=m"(saved) :: "memory");
        KASSERT(saved == 0 && task->fpu_saved);
        const auto& c = task->GetContext();
        KASSERT(c.cs == ts::kUserCode && c.ss == ts::kUserData);
        KASSERT(c.eip >= code && c.eip < code + size);
        KASSERT(c.esp == top - 16 || c.esp == top - 20);
        KASSERT(c.gs == 0 && c.fs == 0 && (c.eflags & 0x600u) == 0x600u);
        KASSERT((c.eflags & 0x3000u) == 0 && c.edi == 0x24681357u);
        KASSERT(c.ebx > previous && c.ebx != failure);
        previous = c.ebx;
        KASSERT(task->GetTotalRuntime() >= sample + 1);
    }
    KASSERT(scheduler.KillTask(tid));
    scheduler.ReapZombies();
    KASSERT(!scheduler.IsAlive(tid) && AddressSpace::Count() == initial_spaces);
    kos::console::Logger::Log("ring3-context: CPL3 + PIT + context + x87 PASS");
}
