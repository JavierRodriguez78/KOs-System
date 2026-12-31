#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <lib/stdio.hpp>
#include <memory/paging.hpp>
#include <memory/heap.hpp>
#include <memory/pmm.hpp>
#include <drivers/gpu/native_mmio.hpp>
#include <drivers/gpu/native_iommu_store.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_smp_begin[], kos_ring3_smp_end[];

static void RunRing3SmpProbe() {
    namespace smp = kos::arch::x86::smp;
    using namespace kos::memory;
    using namespace kos::process;
    auto& scheduler = *g_scheduler;
    const auto cpus = smp::OnlineCount();
    KASSERT(cpus == smp::DetectedCount() && (cpus == 1 || cpus == 2 || cpus == 4));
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
    // Real shared page tables after SMP is online. No read or write to the
    // synthetic physical extent; only the mapping and lifetime are exercised.
    using namespace kos::drivers::gpu::native_pci;
    using State=Paging::RuntimeMmioState;
    constexpr uint32_t pa=0xd6000000u,alias=0xd6bff000u;
    constexpr uint32_t mmioFlags=Paging::Present|Paging::WriteThrough|Paging::CacheDisable;
    const Bar bar{BarKind::Mem32,pa,false};
    const Resource resource{pa,0x10000,true};
    uint32_t lease=0,other=0;
    KASSERT(Paging::GetRuntimeMmioState()==State::Idle);
    // The overlap is with the entire resource, not just the mapped page.
    KASSERT(!PMM::FirmwareRamOverlap(pa,0x02000000u));
    KASSERT(kos::drivers::gpu::iommu_firmware::McfgBlocksMmio(pa,0x02000000u) &&
            !kos::drivers::gpu::iommu_firmware::McfgBlocksMmio(pa,PAGE_SIZE));
    KASSERT(!Paging::OpenRuntimeMmio(pa,0x02000000u,pa,1,0,4) && !Paging::GetFlags(va));
    KASSERT(!Paging::OpenRuntimeMmio(0xd7000000u,PAGE_SIZE,0xd7000000u,1,0,4));
    KASSERT(Paging::GetRuntimeMmioState()==State::Idle);
    kos::console::Logger::Log("runtime-mmio: ECAM full-extent conflict denied PASS");
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    KASSERT(!Paging::OpenRuntimeMmio(pa,resource.size,pa,1,0,4));
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    Resource unknown=resource;unknown.verified=false;
    KASSERT(OpenRuntimeMapping(bar,unknown,0,4,lease)==Result::NoExtent && !lease);
    Bar prefetch=bar;prefetch.prefetchable=true;
    KASSERT(OpenRuntimeMapping(prefetch,resource,0,4,lease)==Result::BadBar && !lease);
    const auto ram=PMM::AllocFrame();
    KASSERT(ram && !Paging::OpenRuntimeMmio(ram,PAGE_SIZE,ram,1,0,4));
    PMM::FreeFrame(ram);
    KASSERT(!Paging::OpenRuntimeMmio(pa,resource.size,pa,2,0,4)); // excess pages
    KASSERT(!Paging::GetFlags(alias));
    Paging::MapPage(alias,pa+0x8000,mmioFlags);
    KASSERT(Paging::GetPhys(alias)==pa+0x8000);
    KASSERT(OpenRuntimeMapping(bar,resource,0x1ffe,4,lease)==Result::Busy);
    Paging::UnmapPage(alias);
    // A private legacy program table can also have a non-RAM mapping.
    // Switch CR3 with IRQs off, never touch the fake target.
    const auto legacy=AddressSpace::Create();
    KASSERT(legacy);
    uint32_t savedCr3;
    asm volatile("pushfl; popl %0; cli; mov %%cr3,%1" : "=r"(flags),"=r"(savedCr3) :: "memory");
    AddressSpace::Activate(legacy);
    Paging::MapPage(AddressSpace::kProgramBase,pa+0x9000,mmioFlags);
    KASSERT(Paging::GetPhys(AddressSpace::kProgramBase)==pa+0x9000);
    AddressSpace::Activate(savedCr3);
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    KASSERT(OpenRuntimeMapping(bar,resource,0x1ffe,4,lease)==Result::Busy);
    asm volatile("pushfl; popl %0; cli" : "=r"(flags) :: "memory");
    AddressSpace::Activate(legacy);
    Paging::UnmapPage(AddressSpace::kProgramBase);
    AddressSpace::Activate(savedCr3);
    asm volatile("pushl %0; popfl" :: "r"(flags) : "memory", "cc");
    AddressSpace::Release(legacy);
    const auto pd=AddressSpace::CreateUser();
    KASSERT(pd && !AddressSpace::EffectiveFlags(pd,va));
    KASSERT(OpenRuntimeMapping(bar,resource,0x1ffe,4,lease)==Result::Ok && lease);
    KASSERT(Paging::GetRuntimeMmioState()==State::Active &&
            Paging::GetPhys(va)==pa+0x1000 && Paging::GetPhys(va+PAGE_SIZE)==pa+0x2000 &&
            Paging::GetFlags(va)==mmioFlags && !Paging::GetFlags(va+2*PAGE_SIZE) &&
            AddressSpace::EffectiveFlags(pd,va)==Paging::Present);
    // A newly created isolated space shares the same supervisor-only PDE.
    const auto newPd=AddressSpace::CreateUser();
    KASSERT(newPd && AddressSpace::EffectiveFlags(newPd,va)==Paging::Present);
    KASSERT(OpenRuntimeMapping(bar,resource,0,4,other)==Result::Busy && !other);
    KASSERT(!Paging::PinRuntimeMmio(lease,3,2).ticket && !Paging::PinRuntimeMmio(lease,0,0).ticket);
    Paging::RuntimeMmioPin pins[Paging::RuntimeMmioMaxPins]{};
    for (auto& pin:pins) {
        pin=Paging::PinRuntimeMmio(lease,0,4);
        KASSERT(pin.ticket && pin.address==va+0xffe);
    }
    KASSERT(!Paging::PinRuntimeMmio(lease,0,4).ticket && !Paging::CloseRuntimeMmio(lease));
    Paging::MapPage(va,pa+0x9000,Paging::Present|Paging::RW|Paging::User);
    Paging::RemapPageFlags(va,Paging::Present|Paging::RW|Paging::User);
    Paging::UnmapPage(va);
    Paging::MapPage(alias,pa+0x8000,mmioFlags);
    KASSERT(Paging::GetPhys(va)==pa+0x1000 && Paging::GetFlags(va)==mmioFlags && !Paging::GetFlags(alias));
    for (auto& pin:pins) KASSERT(Paging::UnpinRuntimeMmio(lease,pin.ticket));
    KASSERT(!Paging::UnpinRuntimeMmio(lease,pins[0].ticket));
    const auto stale=lease;
    KASSERT(Paging::CloseRuntimeMmio(lease) && Paging::GetRuntimeMmioState()==State::Idle &&
            !Paging::GetFlags(va) && !AddressSpace::EffectiveFlags(pd,va) &&
            !AddressSpace::EffectiveFlags(newPd,va));
    lease=0;
    KASSERT(OpenRuntimeMapping(bar,resource,0,4,lease)==Result::Ok && lease!=stale);
    KASSERT(!Paging::CloseRuntimeMmio(stale) && !Paging::PinRuntimeMmio(stale,0,4).ticket);
    const auto fresh=Paging::PinRuntimeMmio(lease,0,4);
    KASSERT(fresh.ticket && fresh.ticket!=pins[0].ticket &&
            !Paging::UnpinRuntimeMmio(lease,pins[0].ticket) &&
            Paging::UnpinRuntimeMmio(lease,fresh.ticket));
    KASSERT(Paging::CloseRuntimeMmio(lease));
    AddressSpace::Release(newPd);AddressSpace::Release(pd);
    kos::console::Logger::Log("runtime-mmio: real shared PTE + private alias exclusion + bounded pins + revoke PASS");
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
        lease=0;
        // Two-CPU optional local run tests acquisition failure before any
        // token can escape; standard four-CPU run tests failed revocation.
        if (cpus==2) {
            smp::SuppressMmioTlbAckForProbe(1);
            KASSERT(OpenRuntimeMapping(bar,resource,0,4,lease)==Result::Busy && !lease);
        } else {
            KASSERT(OpenRuntimeMapping(bar,resource,0,4,lease)==Result::Ok && lease);
            smp::SuppressMmioTlbAckForProbe(1);
            KASSERT(!Paging::CloseRuntimeMmio(lease));
        }
        const auto failed=smp::LastMmioTlbResultForProbe();
        KASSERT(failed.status==Tlb::Timeout && failed.epoch>last &&
                failed.expected==expected && failed.acknowledged==(expected&~2u));
        KASSERT(Paging::GetRuntimeMmioState()==State::Quarantined);
        smp::SuppressMmioTlbAckForProbe(smp::kMaxCpus);
        KASSERT(smp::InvalidateMmioWindow(va, 1).status == Tlb::Poisoned);
        KASSERT(!Paging::GetFlags(va) && !Paging::PinRuntimeMmio(lease,0,4).ticket &&
                !Paging::CloseRuntimeMmio(lease) && OpenRuntimeMapping(bar,resource,0,4,other)==Result::Busy);
        Paging::MapPage(alias,pa+0x8000,mmioFlags);
        KASSERT(!Paging::GetFlags(alias)); // entire resource remains reserved
        kos::console::Logger::Log("runtime-mmio: lost ack keeps resource quarantined + no new pins or aliases PASS");
        kos::console::Logger::Log("mmio-tlb: missing remote ack timeout + permanent refusal PASS");
    }
    kos::console::Logger::Log("ring3-smp: pinned tasks + LAPIC/x87 + reuse + exits PASS");
}
