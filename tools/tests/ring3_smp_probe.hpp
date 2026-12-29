#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>
#include <memory/paging.hpp>
#include <memory/heap.hpp>
#include <memory/pmm.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_smp_begin[], kos_ring3_smp_end[];

static void RunRing3SmpProbe() {
    namespace smp = kos::arch::x86::smp;
    using namespace kos::memory;
    using namespace kos::process;
    auto& scheduler = *g_scheduler;
    const auto cpus = smp::OnlineCount();
    KASSERT(cpus == smp::DetectedCount() && (cpus == 1 || cpus == 4));
    KASSERT(!Paging::OpenBootMmio(0xd6000000u,0x10000,0xd6000000u,1));
    KASSERT(!Paging::GetFlags(Paging::BootMmioBase));
    kos::console::Logger::Log("boot-mmio: sealed before SMP; runtime admission denied PASS");
    // The sealed PDE stays empty: INVLPG is safe on nonpresent pages and
    // never reads a GPU or creates a mapping. Each CPU acknowledges only
    // after executing every INVLPG in the exact requested range.
    using Tlb = smp::MmioTlbStatus;
    constexpr uint32_t va = Paging::BootMmioBase;
    KASSERT(smp::InvalidateMmioWindow(va, 0).status == Tlb::Invalid);
    KASSERT(smp::InvalidateMmioWindow(va+1, 1).status == Tlb::Invalid);
    KASSERT(smp::InvalidateMmioWindow(va-4096, 1).status == Tlb::Invalid);
    KASSERT(smp::InvalidateMmioWindow(va+0xf000, 2).status == Tlb::Invalid);
    KASSERT(smp::InvalidateMmioWindow(0xfffff000u, 2).status == Tlb::Invalid);
    uint32_t flags;
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    KASSERT(smp::InvalidateMmioWindow(va, 1).status == Tlb::Unavailable);
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    const uint32_t expected = (1u << cpus) - 1u;
    uint32_t last = 0;
    const uint32_t ranges[] = {1u, 16u, 2u};
    for (uint32_t pages : ranges) {
        const auto result = smp::InvalidateMmioWindow(va, pages);
        KASSERT(result.status == Tlb::Complete && result.epoch > last &&
                result.expected == expected && result.acknowledged == expected);
        last = result.epoch;
    }
    kos::console::Logger::Log("mmio-tlb: bounded range + all online CPU epoch acknowledgments PASS");
    const auto spaces = AddressSpace::Count();
    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t data = code + PAGE_SIZE;
    constexpr uint32_t stack = data + 2 * PAGE_SIZE;
    const auto size = (uint32_t)kos_ring3_smp_end - (uint32_t)kos_ring3_smp_begin;
    KASSERT(size > 0 && size < PAGE_SIZE);
    uint32_t free_after_warmup = 0, heap_used_after_warmup = 0;
    virt_addr_t heap_end_after_warmup = 0;
    for (unsigned round = 0; round < 3; ++round) {
        struct Job { uint32_t id, cookie, cpu; } jobs[12]{};
        uint32_t count = 0;
        for (unsigned wave = 0; wave < 3; ++wave) {
            for (uint32_t cpu = 0; cpu < cpus; ++cpu) {
                const auto pd = AddressSpace::CreateUser();
                const uint32_t cookie = 21 + round * 16 + count;
                KASSERT(pd && AddressSpace::MapUserPages(pd, code, 1, false));
                KASSERT(AddressSpace::MapUserPages(pd, data, 1, true));
                KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
                KASSERT(AddressSpace::InitializeUserPage(pd, code, kos_ring3_smp_begin, size));
                KASSERT(AddressSpace::InitializeUserPage(pd, data, &cookie, sizeof(cookie)));
                const auto id = scheduler.CreateUserTask(pd, code, stack + PAGE_SIZE, "ring3-smp", false, cpu);
                KASSERT(id && !scheduler.SetTaskAffinity(id, -1));
                jobs[count++] = {id, cookie, cpu};
            }
        }
        uint32_t remaining = count, ticks[4]{};
        for (uint32_t attempt = 0; remaining && attempt < 160; ++attempt) {
            SchedulerAPI::SleepThread(40);
            scheduler.ReapZombies();
            for (auto& job : jobs) {
                if (!job.id) continue;
                UserFaultStatus fault{};
                KASSERT(!scheduler.TakeUserFault(job.id, fault));
                uint8_t code = 0, cpu = 255;
                uint32_t written = 0, runtime = 0;
                if (!scheduler.TakeUserExit(job.id, code, nullptr, 0, written, &cpu, &runtime))
                    continue;
                KASSERT(code == job.cookie && cpu == job.cpu && written == 0);
                ticks[cpu] += runtime;
                job.id = 0;
                --remaining;
            }
        }
        KASSERT(!remaining && AddressSpace::Count() == spaces);
        for (uint32_t cpu = 0; cpu < cpus; ++cpu) KASSERT(ticks[cpu] > 0);
        if (!round) {
            free_after_warmup = PMM::FreeFrames();
            heap_end_after_warmup = Heap::End();
            heap_used_after_warmup = Heap::Used();
        }
        // Heap keeps its backing pages after free; distinguish that cache
        // from leaked task stacks or user page directories.
        const auto free_now = PMM::FreeFrames();
        const auto heap_pages = (Heap::End() - heap_end_after_warmup) / PAGE_SIZE;
        char trace[112];
        kos::sys::snprintf(trace, sizeof(trace), "ring3-smp: round %u, free %u vs %u, heap pages %u, heap live %u vs %u",
                           round, free_now, free_after_warmup, (uint32_t)heap_pages,
                           Heap::Used(), heap_used_after_warmup);
        kos::console::Logger::Log(trace);
        KASSERT(free_now + heap_pages == free_after_warmup);
        KASSERT(Heap::Used() == heap_used_after_warmup);
    }
    if (cpus > 1) {
        smp::SuppressMmioTlbAckForProbe(1);
        const auto failed = smp::InvalidateMmioWindow(va, 1);
        KASSERT(failed.status == Tlb::Timeout && failed.epoch > last &&
                failed.expected == expected && !(failed.acknowledged & 2u) &&
                (failed.acknowledged & 1u));
        smp::SuppressMmioTlbAckForProbe(smp::kMaxCpus);
        KASSERT(smp::InvalidateMmioWindow(va, 1).status == Tlb::Poisoned);
        kos::console::Logger::Log("mmio-tlb: missing remote ack timeout + permanent refusal PASS");
    }
    kos::console::Logger::Log("ring3-smp: pinned tasks + LAPIC/x87 + reuse + exits PASS");
}
