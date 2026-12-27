#pragma once
#include <arch/x86/memory/tss.hpp>
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <memory/paging.hpp>
#include <memory/pmm.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

extern kos::process::UserFaultStatus kos_ring3_test_fault;
extern "C" const uint8_t kos_ring3_fault_begin[], kos_ring3_fault_return[], kos_ring3_fault_end[];
extern "C" const uint8_t kos_ring3_peer_begin[], kos_ring3_peer_end[];

static void RunRing3FaultProbe() {
    namespace ts = kos::arch::x86::tss;
    using namespace kos::memory;
    using namespace kos::process;
    auto& scheduler = *g_scheduler;
    const auto spaces_before = AddressSpace::Count();
    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t stack = code + 2 * PAGE_SIZE;
    constexpr uint32_t top = stack + PAGE_SIZE;
    struct Task { uint32_t id, entry_top; };
    auto spawn = [&](const uint8_t* text, const uint8_t* end, const char* name) -> Task {
        const auto size = (uint32_t)end - (uint32_t)text;
        const auto pd = AddressSpace::CreateUser();
        KASSERT(size > 0 && size < PAGE_SIZE);
        KASSERT(pd && AddressSpace::MapUserPages(pd, code, 1, false));
        KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
        KASSERT(AddressSpace::InitializeUserPage(pd, code, text, size));
        // Take IDs before the timer can run the short-lived new task.
        uint32_t flags;
        asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
        const auto tid = scheduler.CreateUserTask(pd, code, top, name, false, affinity::kCpu0);
        auto* task = scheduler.FindTask(tid);
        KASSERT(task && task->EntryStackTop());
        const Task result{task->GetId(), task->EntryStackTop()};
        asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
        return result;
    };
    auto released = [](uint32_t entry_top) {
        for (auto v = entry_top - ts::kEntryStackBytes; v < entry_top; v += PAGE_SIZE)
            KASSERT(!(Paging::GetFlags(v) & Paging::Present));
    };

    const auto peer = spawn(kos_ring3_peer_begin, kos_ring3_peer_end, "ring3-peer");
    const auto expected_ip = code + (uint32_t)kos_ring3_fault_return - (uint32_t)kos_ring3_fault_begin;
    const UserFaultStatus cases[] = {{13, 0, expected_ip, 0},
                                    {14, 4, expected_ip, 0x00556000},
                                    {6, 0, expected_ip, 0}};
    uint32_t last_ticks = 0;
    uint32_t free_after_warmup = 0;
    for (const auto& expected : cases) {
        kos_ring3_test_fault = expected;
        const auto child = spawn(kos_ring3_fault_begin, kos_ring3_fault_end, "ring3-fault-sample");
        UserFaultStatus actual{};
        bool ready = false;
        for (unsigned attempt = 0; attempt < 30 && !ready; ++attempt) {
            SchedulerAPI::SleepThread(40);
            scheduler.ReapZombies();
            ready = scheduler.TakeUserFault(child.id, actual);
        }
        KASSERT(ready && actual.vector == expected.vector && actual.error == expected.error);
        KASSERT(actual.instruction == expected.instruction && actual.address == expected.address);
        KASSERT(!scheduler.TakeUserFault(child.id, actual));
        KASSERT(!scheduler.IsAlive(child.id) && scheduler.IsAlive(peer.id));
        released(child.entry_top);
        KASSERT(AddressSpace::Count() == spaces_before + 1);
        auto* survivor = scheduler.FindTask(peer.id);
        KASSERT(survivor && survivor->GetTotalRuntime() > last_ticks);
        last_ticks = survivor->GetTotalRuntime();
        if (!free_after_warmup) free_after_warmup = PMM::FreeFrames();
        KASSERT(PMM::FreeFrames() == free_after_warmup);
    }
    KASSERT(scheduler.KillTask(peer.id));
    scheduler.ReapZombies();
    released(peer.entry_top);
    KASSERT(!scheduler.IsAlive(peer.id) && AddressSpace::Count() == spaces_before);
    kos::console::Logger::Log("ring3-fault: 3 synthetic faults + peer + cleanup PASS");
}
