#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <kos/user_syscall.h>
#include <memory/paging.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_syscall_begin[], kos_ring3_syscall_end[];

static void RunRing3SyscallProbe() {
    using namespace kos::memory;
    using namespace kos::process;
    // The production gate must distinguish privilege level even though
    // kernel code can invoke it. Test the public C wrapper as well.
    KASSERT(kos_user_syscall3(KOS_SC_DISCOVER, 0, 0, 0) == KOS_SC_E_CONTEXT);

    struct Idtr { uint16_t limit; uint32_t base; } __attribute__((packed));
    Idtr idtr{};
    asm volatile("sidt %0" : "=m"(idtr));
    KASSERT(idtr.limit >= KOS_SC_VECTOR * 8 + 7);
    const auto* idt = reinterpret_cast<const uint8_t*>(idtr.base);
    KASSERT(idt[KOS_SC_VECTOR * 8 + 5] == 0xEE);  // present, DPL3, i386 interrupt gate
    for (unsigned vector = 0x20; vector < 0x50; ++vector)
        KASSERT((idt[vector * 8 + 5] & 0x60) == 0); // hardware IRQs and IPIs stay DPL0
    KASSERT((idt[0x51 * 8 + 5] & 0x60) == 0);    // legacy software scheduler gate

    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t stack = code + 2 * PAGE_SIZE;
    constexpr uint32_t top = stack + PAGE_SIZE;
    auto& scheduler = *g_scheduler;
    const auto before = AddressSpace::Count();
    const auto pd = AddressSpace::CreateUser();
    const auto size = (uint32_t)kos_ring3_syscall_end - (uint32_t)kos_ring3_syscall_begin;
    KASSERT(pd && size > 0 && size < PAGE_SIZE);
    KASSERT(AddressSpace::MapUserPages(pd, code, 1, false));
    KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
    KASSERT(AddressSpace::InitializeUserPage(pd, code, kos_ring3_syscall_begin, size));
    const auto tid = scheduler.CreateUserTask(pd, code, top, "ring3-syscall", false, affinity::kCpu0);
    auto* task = scheduler.FindTask(tid);
    KASSERT(task);
    const auto id = task->GetId();
    bool passed = false;
    for (unsigned i = 0; i < 30 && !passed; ++i) {
        SchedulerAPI::SleepThread(40);
        KASSERT(scheduler.IsAlive(id));
        const auto status = task->GetContext().esi;
        KASSERT(status != 0x104BAD);
        passed = status == 0x104FA17;
    }
    KASSERT(passed && task->fpu_saved && task->GetContext().esp == top - KOS_SC_ABI_INFO_SIZE);
    KASSERT(scheduler.KillTask(id));
    scheduler.ReapZombies();
    KASSERT(AddressSpace::Count() == before);
    kos::console::Logger::Log("ring3-syscall: version + errors + copy + yield PASS");
}
