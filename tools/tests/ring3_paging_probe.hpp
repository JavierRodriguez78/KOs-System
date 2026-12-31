#pragma once
#include <memory/paging.hpp>
#include <memory/pmm.hpp>
#include <console/logger.hpp>
#include <common/panic.hpp>
#include <drivers/gpu/native_mmio.hpp>
#include <drivers/gpu/native_iommu_store.hpp>

// Test real PTEs in a disposable QEMU boot, never load/store a byte
// at the synthetic MMIO address, and never query physical GPU hardware.
static void RunBootMmioProbe() {
    using namespace kos::memory;
    using namespace kos::drivers::gpu::native_pci;
    constexpr uint32_t va=Paging::BootMmioBase,pa=0xd6000000u,alias=0xd6bff000u;
    constexpr uint32_t flags=Paging::Present|Paging::CacheDisable|Paging::WriteThrough;
    const Bar bar{BarKind::Mem32,pa,false};
    const Resource resource{pa,0x10000,true};
    KASSERT(PMM::FirmwareMapAvailable() && !PMM::FirmwareRamOverlap(pa,resource.size));
    KASSERT(!Paging::GetFlags(va) && !Paging::GetFlags(alias));
    // ECAM fixture overlaps the resource tail, NOT the requested page.
    KASSERT(!PMM::FirmwareRamOverlap(pa,0x02000000u));
    KASSERT(kos::drivers::gpu::iommu_firmware::McfgBlocksMmio(pa,0x02000000u) &&
            !kos::drivers::gpu::iommu_firmware::McfgBlocksMmio(pa,PAGE_SIZE));
    KASSERT(!Paging::OpenBootMmio(pa,0x02000000u,pa,1) && !Paging::GetFlags(va));
    KASSERT(!Paging::OpenBootMmio(0xd7000000u,PAGE_SIZE,0xd7000000u,1));
    kos::console::Logger::Log("boot-mmio: ECAM full-extent conflict denied PASS");
    BootMapping mapping,other;
    Resource unknown=resource; unknown.verified=false;
    KASSERT(mapping.Open(bar,unknown,0,4)==Result::NoExtent);
    Bar prefetch=bar;prefetch.prefetchable=true;
    KASSERT(mapping.Open(prefetch,resource,0,4)==Result::BadBar);
    const auto ram=PMM::AllocFrame();
    KASSERT(ram);
    KASSERT(!Paging::OpenBootMmio(ram,PAGE_SIZE,ram,1));
    PMM::FreeFrame(ram);
    // An alias outside the requested window but within the complete extent
    // must block the lease. No actual register access.
    Paging::MapPage(alias,pa+0x8000,flags);
    KASSERT(Paging::GetPhys(alias)==pa+0x8000);
    KASSERT(mapping.Open(bar,resource,0x1ffe,4)==Result::Busy);
    Paging::UnmapPage(alias);
    KASSERT(!Paging::GetFlags(alias));
    const auto baseline=PMM::FreeFrames();
    // Cross a page boundary. Only those two kernel PTEs may appear.
    KASSERT(mapping.Open(bar,resource,0x1ffe,4)==Result::Ok);
    KASSERT(mapping.Plan() && mapping.Plan()->pages==2 &&
            mapping.Plan()->byte_offset==0xffe && mapping.Plan()->physical_page==pa+0x1000);
    KASSERT(Paging::GetPhys(va)==pa+0x1000 && Paging::GetPhys(va+PAGE_SIZE)==pa+0x2000);
    KASSERT(Paging::GetFlags(va)==flags && Paging::GetFlags(va+PAGE_SIZE)==flags &&
            !Paging::GetFlags(va+2*PAGE_SIZE));
    KASSERT(AddressSpace::EffectiveFlags(0,va)==Paging::Present);
    KASSERT(other.Open(bar,resource,0,4)==Result::Busy);
    KASSERT(!AddressSpace::CreateUser() && !AddressSpace::Create());
    KASSERT(PMM::FreeFrames()==baseline);
    KASSERT(!Paging::SealBootMmio()); // must close before AP startup
    // Generic mapping, remapping and unmapping cannot touch this window,
    // nor create an alias to another page of the active resource.
    Paging::MapPage(va,pa+0x9000,Paging::Present|Paging::RW|Paging::User);
    Paging::RemapPageFlags(va,Paging::Present|Paging::RW|Paging::User);
    Paging::UnmapPage(va);
    Paging::MapPage(alias,pa+0x8000,flags);
    KASSERT(Paging::GetPhys(va)==pa+0x1000 && Paging::GetFlags(va)==flags &&
            !Paging::GetFlags(alias));
    KASSERT(mapping.Reset() && !Paging::GetFlags(va) && !Paging::GetFlags(va+PAGE_SIZE));
    const auto token1=Paging::OpenBootMmio(pa,resource.size,pa,1);
    KASSERT(token1 && Paging::CloseBootMmio(token1));
    const auto token2=Paging::OpenBootMmio(pa,resource.size,pa,1);
    KASSERT(token2 && token2!=token1 && !Paging::CloseBootMmio(token1) &&
            Paging::GetPhys(va)==pa);
    KASSERT(Paging::CloseBootMmio(token2) && !Paging::GetFlags(va) &&
            PMM::FreeFrames()==baseline);
    kos::console::Logger::Log("boot-mmio: real PTE, exclusivity, stale token, revoke PASS");
}
static void RunRing3PagingTest() {
    RunBootMmioProbe();
    using namespace kos::memory;
    using kos::console::Logger;
    constexpr uint32_t P = Paging::Present, W = Paging::RW, U = Paging::User;
    constexpr uint32_t base = AddressSpace::kProgramBase;
    constexpr uint32_t edge = base + 4u * 1024 * 1024 - PAGE_SIZE;
    constexpr uint32_t kernel_text = 0x00100000u;
    const auto baseline = PMM::FreeFrames();
    const auto spaces = AddressSpace::Count();
    bool ok = true;
    uint32_t shared_tables = 0;
    const auto check = [&](bool test, const char* message) {
        if (!test) { Logger::LogKV("ring3-paging failure", message); ok = false; }
    };
    check(Paging::WriteProtectionEnabled(), "CR0.WP after legacy table init");
    check(PMM::FirmwareMapAvailable(), "GRUB firmware map captured");
    PMM::FreeFrame(0x1000u);  // permanently reserved low frame, never release
    PMM::FreeFrame(kernel_text);
    check(PMM::FreeFrames()==baseline,"reserved frames cannot be returned");
    const auto frame=PMM::AllocFrame();
    check(frame && PMM::FirmwareRamOverlap(frame,PAGE_SIZE),"allocated frame is firmware RAM");
    if (frame) PMM::FreeFrame(frame);
    check(PMM::FreeFrames()==baseline,"normal frame remains reusable");

    for (int32_t budget = 0; budget < 2; ++budget) {
        AddressSpace::TestFailAllocAfter(budget);
        const auto pd = AddressSpace::CreateUser();
        check(!pd && PMM::FreeFrames() == baseline && AddressSpace::Count() == spaces,
              "directory allocation rollback");
        if (pd) AddressSpace::Release(pd);
    }
    AddressSpace::TestFailAllocAfter(-1);
    const auto a = AddressSpace::CreateUser();
    const auto b = AddressSpace::CreateUser();
    const auto legacy = AddressSpace::Create();
    check(a && b && legacy, "create two isolated spaces and one legacy");
    if (a && b && legacy) {
        {
            using namespace kos::drivers::gpu::native_pci;
            BootMapping m;
            KASSERT(m.Open({BarKind::Mem32,0xd6000000u,false},{0xd6000000u,0x10000,true},0,4)==Result::Busy);
        }
        check(AddressSpace::EffectiveFlags(a, 0) == 0 &&
              AddressSpace::EffectiveFlags(a, 0x7F000u) == 0, "null and legacy API unmapped");
        check(AddressSpace::TestPhysicalAddress(legacy, 0x7F000u) != 0, "legacy API preserved");
        check(AddressSpace::EffectiveFlags(a, kernel_text) == P &&
              AddressSpace::TestPhysicalAddress(a, kernel_text) == kernel_text,
              "legacy fixed table remains mapped supervisor read-only");
        check(AddressSpace::EffectiveFlags(a, a) == (P | W) &&
              AddressSpace::EffectiveFlags(a, 0x02000000u) == (P | W),
              "page directory alias and heap are supervisor");
        check(AddressSpace::EffectiveFlags(a, base) == 0, "no inherited low identity mapping in user range");
        check(!AddressSpace::MapUserPages(legacy, base, 1, true) &&
              !AddressSpace::MapUserPages(a, 0, 1, true) &&
              !AddressSpace::MapUserPages(a, base + 1, 1, true) &&
              !AddressSpace::MapUserPages(a, edge, 0xFFFFFFFFu, true) &&
              !AddressSpace::MapUserPages(a, AddressSpace::kProgramEnd - PAGE_SIZE, 2, true),
              "reject mode, invalid range, alignment and overflow");
        check(AddressSpace::MapUserPages(a, base, 1, false), "map read-only page");
        const auto f1 = AddressSpace::TestPhysicalAddress(a, base);
        check(f1 && AddressSpace::EffectiveFlags(a, base) == (P | U), "combined read-only user flags");
        if (f1) {
            static uint8_t memory[PAGE_SIZE];
            bool zero = AddressSpace::TestReadUserPage(a, base, memory, PAGE_SIZE);
            for (uint32_t i = 0; i < PAGE_SIZE; ++i) if (memory[i]) zero = false;
            check(zero, "new page is zeroed");
            const uint8_t data[] = {42, 71, 3};
            check(AddressSpace::InitializeUserPage(a, base, data, sizeof(data)) &&
                  AddressSpace::TestReadUserPage(a, base, memory, 4) &&
                  memory[0] == 42 && memory[2] == 3 && memory[3] == 0 &&
                  AddressSpace::EffectiveFlags(a, base) == (P | U), "load through the supervisor window");
            // a frame inside the kernel's identity map is reachable only by the kernel
            if (f1 < 64u * 1024 * 1024 && (f1 < AddressSpace::kProgramBase || f1 >= AddressSpace::kProgramEnd))
                check(AddressSpace::EffectiveFlags(a, f1) == (P | W), "identity alias is supervisor");
        }
        const auto before_failure = PMM::FreeFrames();
        for (int32_t budget = 0; budget < 3; ++budget) {
            AddressSpace::TestFailAllocAfter(budget);
            check(!AddressSpace::MapUserPages(a, edge, 2, true) &&
                   AddressSpace::EffectiveFlags(a, edge) == 0 &&
                   AddressSpace::EffectiveFlags(a, edge + PAGE_SIZE) == 0 &&
                   AddressSpace::ProgramPages(a) == 1 && PMM::FreeFrames() == before_failure,
                  "rollback across PDE boundary without touching existing mapping");
        }
        AddressSpace::TestFailAllocAfter(-1);
        check(AddressSpace::MapUserPages(a, edge, 2, true) &&
              AddressSpace::EffectiveFlags(a, edge) == (P | U | W) &&
              AddressSpace::EffectiveFlags(a, edge + PAGE_SIZE) == (P | U | W),
              "writable pages across PDE boundary");
        check(!AddressSpace::MapUserPages(a, base, 2, true) &&
              AddressSpace::EffectiveFlags(a, base) == (P | U) &&
              AddressSpace::EffectiveFlags(a, base + PAGE_SIZE) == 0, "no overlap or permission widening");
        check(AddressSpace::EffectiveFlags(b, edge) == 0 &&
              AddressSpace::MapUserPages(b, base, 1, true) &&
              AddressSpace::TestPhysicalAddress(b, base) != f1, "same user VA has distinct backing");
        check(AddressSpace::EffectiveFlags(999, base) == 0, "unknown directory fails closed");
        // Exercise real propagation by mapping a disposable supervisor alias
        // in a high PDE that neither the loader nor any device uses.
        constexpr uint32_t alias = 0xD6BFF000u;
        if (!AddressSpace::EffectiveFlags(0, alias) && f1) {
            const auto free_before = PMM::FreeFrames();
            Paging::MapPage(alias, f1, P | W);
            shared_tables = free_before - PMM::FreeFrames();
            check(shared_tables <= 1, "kernel map uses at most one new shared table");
            check(AddressSpace::EffectiveFlags(a, alias) == (P | W) &&
                  AddressSpace::TestPhysicalAddress(b, alias) == f1, "new shared PDE is supervisor");
            Paging::UnmapPage(alias);
            check(AddressSpace::EffectiveFlags(a, alias) == 0 &&
                  AddressSpace::EffectiveFlags(b, alias) == 0, "shared unmap propagates");
            // Generic mapping keeps its empty table, so account for this
            // kernel-owned allocation separately from the isolated spaces.
        } else check(false, "disposable alias must start unmapped");
    }
    if (a) AddressSpace::Release(a);
    if (b) AddressSpace::Release(b);
    if (legacy) AddressSpace::Release(legacy);
    check(AddressSpace::Count() == spaces, "all test address spaces released");
    check(PMM::FreeFrames() == baseline - shared_tables,
          "no isolated frames or page tables leaked");
    Logger::Log(ok ? "ring3-paging: PASS" : "ring3-paging: FAIL");
}
