#pragma once
#include <memory/paging.hpp>
#include <memory/pmm.hpp>
#include <console/logger.hpp>

static void RunRing3PagingTest() {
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
