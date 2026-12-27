#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <lib/user_elf.hpp>
#include <memory/paging.hpp>
#include <memory/pmm.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_elf_begin[], kos_ring3_elf_end[];

static void RunRing3ElfProbe() {
    using namespace kos::lib;
    using namespace kos::memory;
    using namespace kos::process;
    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t data = code + PAGE_SIZE;
    constexpr uint32_t top = AddressSpace::kProgramEnd;
    constexpr uint32_t stack = top - UserElf::kStackBytes;
    const auto* image = kos_ring3_elf_begin;
    const auto size = (uint32_t)kos_ring3_elf_end - (uint32_t)image;
    const char* const argv[] = {"probe", "hola"};
    static uint8_t edited[32768];
    KASSERT(size < sizeof(edited) && size >= 52);
    const auto spaces = AddressSpace::Count();
    const auto free = PMM::FreeFrames();
    auto patch32 = [&](uint32_t offset, uint32_t value, UserElfResult result) {
        KASSERT(offset <= size - 4);
        for (uint32_t i = 0; i < size; ++i) edited[i] = image[i];
        for (uint32_t i = 0; i < 4; ++i) edited[offset + i] = uint8_t(value >> (i * 8));
        UserElf reject;
        KASSERT(reject.Prepare(edited, size, 2, argv) == result && !reject.Directory());
        KASSERT(AddressSpace::Count() == spaces && PMM::FreeFrames() == free);
    };
    const auto phoff = uint32_t(image[28]) | (uint32_t(image[29]) << 8) |
                       (uint32_t(image[30]) << 16) | (uint32_t(image[31]) << 24);
    patch32(16, 0x00030003, UserElfResult::UnsupportedImage); // ET_DYN
    patch32(24, data, UserElfResult::InvalidImage);           // entry in RW
    patch32(28, size, UserElfResult::InvalidImage);           // no table body
    patch32(phoff, 3, UserElfResult::UnsupportedImage);       // PT_INTERP
    patch32(phoff, 2, UserElfResult::UnsupportedImage);       // PT_DYNAMIC
    patch32(phoff + 4, size - 1, UserElfResult::InvalidImage); // file bounds
    patch32(phoff + 20, 0xFFFFFFFFu, UserElfResult::InvalidImage);
    patch32(phoff + 24, 7, UserElfResult::UnsupportedImage);   // W+X
    patch32(phoff + 28, 3, UserElfResult::InvalidImage);       // non power of two
    patch32(phoff + 32 + 8, code + 0x20, UserElfResult::InvalidImage); // overlap
    patch32(phoff + 32 + 8, stack - PAGE_SIZE + 0x20, UserElfResult::InvalidImage); // guard

    UserElf prog;
    KASSERT(prog.Prepare(image, 20, 2, argv) == UserElfResult::InvalidImage);
    char too_long[UserElf::kMaxArgBytes];
    for (auto& ch : too_long) ch = 'x';
    const char* const invalid[] = {too_long};
    KASSERT(prog.Prepare(image, size, 1, invalid) == UserElfResult::InvalidArguments);
    KASSERT(prog.Prepare(image, size, UserElf::kMaxArgs + 1, argv) == UserElfResult::InvalidArguments);
    KASSERT(!prog.Directory() && AddressSpace::Count() == spaces && PMM::FreeFrames() == free);

    // Advance the artificial allocation failure through directory, page
    // tables, segment backing and finally the user's guarded stack.
    uint32_t failed = 0;
    for (int32_t after = 0; after < 64; ++after) {
        AddressSpace::TestFailAllocAfter(after);
        UserElf attempt;
        const auto result = attempt.Prepare(image, size, 2, argv);
        AddressSpace::TestFailAllocAfter(-1);
        if (result == UserElfResult::Ok) break;
        KASSERT(result == UserElfResult::NoMemory && !attempt.Directory());
        KASSERT(AddressSpace::Count() == spaces && PMM::FreeFrames() == free);
        ++failed;
    }
    KASSERT(failed >= 22 && failed < 64 && PMM::FreeFrames() == free);
    KASSERT(prog.Prepare(image, size, 2, argv) == UserElfResult::Ok);
    KASSERT(prog.Prepare(image, size, 2, argv) == UserElfResult::Busy);
    const auto pd = prog.Directory();
    KASSERT(prog.Entry() == code && (prog.StackPointer() & 15u) == 0);
    KASSERT(prog.StackPointer() >= stack && prog.StackPointer() < top);
    KASSERT(AddressSpace::EffectiveFlags(pd, code) == (Paging::Present | Paging::User));
    constexpr uint32_t rw = Paging::Present | Paging::User | Paging::RW;
    KASSERT(AddressSpace::EffectiveFlags(pd, data) == rw);
    KASSERT(AddressSpace::EffectiveFlags(pd, data + 2 * PAGE_SIZE) == rw);
    KASSERT(AddressSpace::EffectiveFlags(pd, stack - PAGE_SIZE) == 0);
    KASSERT(AddressSpace::EffectiveFlags(pd, stack) == rw);
    KASSERT(AddressSpace::EffectiveFlags(pd, top - PAGE_SIZE) == rw);
    KASSERT(AddressSpace::EffectiveFlags(pd, 0) == 0 && AddressSpace::EffectiveFlags(pd, 0x7F000) == 0);

    const uint32_t id = prog.Start("ring3-elf32", false, affinity::kCpu0);
    KASSERT(id && !prog.Directory());
    bool passed = false;
    for (unsigned attempt = 0; attempt < 30 && !passed; ++attempt) {
        SchedulerAPI::SleepThread(40);
        const auto* task = g_scheduler->FindTask(id);
        KASSERT(task && task->GetContext().esi != 0x105BAD);
        passed = task->GetContext().esi == 0x105FA17 && (task->GetContext().cs & 3u) == 3u;
    }
    KASSERT(passed && g_scheduler->KillTask(id));
    g_scheduler->ReapZombies();
    KASSERT(!g_scheduler->IsAlive(id) && AddressSpace::Count() == spaces);
    kos::console::Logger::Log("ring3-elf: linked ELF32 + argv + BSS + guard + rollback PASS");
}
