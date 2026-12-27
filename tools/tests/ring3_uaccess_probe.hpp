#pragma once
#include <common/panic.hpp>
#include <console/logger.hpp>
#include <memory/paging.hpp>
#include <memory/uaccess.hpp>
#include <process/affinity.hpp>
#include <process/scheduler.hpp>

extern "C" const uint8_t kos_ring3_uaccess_begin[], kos_ring3_uaccess_end[];

namespace {
    using namespace kos::memory;
    using namespace kos::memory::uaccess;
    using namespace kos::process;
    constexpr uint32_t code = AddressSpace::kProgramBase;
    constexpr uint32_t writable = code + 2 * PAGE_SIZE;
    constexpr uint32_t split = writable + PAGE_SIZE;
    constexpr uint32_t read_only = split + PAGE_SIZE;
    constexpr uint32_t foreign_only = read_only + PAGE_SIZE;
    constexpr uint32_t stack = foreign_only + 2 * PAGE_SIZE;
    alignas(4) uint8_t seed[PAGE_SIZE];
    alignas(4) uint8_t large[kMaxCopy + 1];
    volatile bool uaccess_passed;
}

extern "C" void kos_ring3_uaccess_check() {
    uint8_t readback[6] = {0xA5, 0xA5, 0xA5, 0xA5, 0xA5, 0xA5};
    const uint8_t payload[] = {7, 8, 9, 10};
    KASSERT(CopyFromUser(readback, sizeof(readback), writable, 1) == Result::Ok);
    KASSERT(readback[0] == 17 && readback[1] == 0xA5);
    KASSERT(CopyToUser(split - 2, payload, sizeof(payload), sizeof(payload)) == Result::Ok);
    KASSERT(CopyFromUser(readback + 1, 4, split - 2, 4) == Result::Ok);
    for (unsigned i = 0; i < sizeof(payload); ++i) KASSERT(readback[i + 1] == payload[i]);
    KASSERT(readback[0] == 17 && readback[5] == 0xA5);

    // Check an entire range before writing, including a failure on page two.
    KASSERT(CopyToUser(read_only - 1, payload, sizeof(payload), 2) == Result::PermissionDenied);
    KASSERT(CopyFromUser(readback, 1, read_only - 1, 1) == Result::Ok && readback[0] == 'A');
    KASSERT(CopyFromUser(readback, 1, read_only, 1) == Result::Ok && readback[0] == 23);
    KASSERT(CopyFromUser(readback, 2, foreign_only - 1, 2) == Result::Unmapped && readback[0] == 23);
    KASSERT(CopyToUser(foreign_only, payload, sizeof(payload), 1) == Result::Unmapped);

    KASSERT(CopyFromUser(readback, 1, 0, 1) == Result::InvalidRange);
    KASSERT(CopyFromUser(readback, 1, 0xFFFFFFFFu, 1) == Result::InvalidRange);
    KASSERT(CopyFromUser(readback, 2, AddressSpace::kProgramEnd - 1, 2) == Result::InvalidRange);
    KASSERT(CopyFromUser(readback, 1, writable, 2) == Result::InvalidArgument);
    KASSERT(CopyToUser(writable, nullptr, 1, 1) == Result::InvalidArgument);
    KASSERT(CopyFromUser(large, sizeof(large), writable + 3, kMaxCopy) == Result::Ok);
    KASSERT(CopyFromUser(large, sizeof(large), writable, sizeof(large)) == Result::TooLarge);
    KASSERT(CopyToUser(writable, large, sizeof(large), sizeof(large)) == Result::TooLarge);
    KASSERT(CopyFromUser(nullptr, 0, 0, 0) == Result::Ok);
    KASSERT(CopyToUser(0, nullptr, 0, 0) == Result::Ok);

    large[0] = 0xA5;
    uint32_t untouched = 87;
    KASSERT(CopyStringFromUser(reinterpret_cast<char*>(large), kMaxCopy, writable + 3, untouched)
            == Result::Unterminated);
    KASSERT(large[0] == 0xA5 && untouched == 87);

    const char str[] = "Kos";
    KASSERT(CopyToUser(split - 2, str, sizeof(str), sizeof(str)) == Result::Ok);
    char out[] = "xxxx";
    uint32_t len = 42;
    KASSERT(CopyStringFromUser(out, 3, split - 2, len) == Result::Unterminated);
    KASSERT(len == 42 && out[0] == 'x' && out[3] == 'x');
    KASSERT(CopyStringFromUser(out, 4, split - 2, len) == Result::Ok);
    KASSERT(len == 3 && out[0] == 'K' && out[1] == 'o' && out[2] == 's' && out[3] == 0 && out[4] == 0);
    KASSERT(CopyStringFromUser(out, 4, foreign_only - 1, len) == Result::Ok && len == 0);
    KASSERT(CopyStringFromUser(out, 4, foreign_only - 3, len) == Result::Ok && len == 2);
    KASSERT(CopyStringFromUser(out, 4, foreign_only, len) == Result::Unmapped && len == 2);
    KASSERT(CopyStringFromUser(out, 4, AddressSpace::kProgramEnd - 1, len) == Result::InvalidRange);
    KASSERT(CopyStringFromUser(out, 0, split - 2, len) == Result::InvalidArgument);
    KASSERT(CopyStringFromUser(reinterpret_cast<char*>(large), sizeof(large), writable, len) == Result::TooLarge);
    KASSERT(CopyStringFromUser(reinterpret_cast<char*>(large), kMaxCopy, writable + 3, len) == Result::Ok);
    uaccess_passed = true;
}

static void RunRing3UaccessProbe() {
    uint8_t probe_byte = 0;
    KASSERT(CopyFromUser(&probe_byte, 1, writable, 1) == Result::NoUserContext);
    const auto spaces = AddressSpace::Count();
    const auto pd = AddressSpace::CreateUser();
    const auto foreign = AddressSpace::CreateUser();
    KASSERT(pd && foreign);
    KASSERT(AddressSpace::MapUserPages(foreign, writable, 1, true));
    KASSERT(AddressSpace::MapUserPages(foreign, foreign_only, 1, true));
    const uint8_t different = 71;
    KASSERT(AddressSpace::InitializeUserPage(foreign, writable, &different, 1));
    KASSERT(AddressSpace::MapUserPages(pd, code, 1, false));
    KASSERT(AddressSpace::MapUserPages(pd, writable, 2, true));
    KASSERT(AddressSpace::MapUserPages(pd, read_only, 1, false));
    KASSERT(AddressSpace::MapUserPages(pd, stack, 1, true));
    const auto final_page = AddressSpace::kProgramEnd - PAGE_SIZE;
    KASSERT(AddressSpace::MapUserPages(pd, final_page, 1, false));

    for (auto& byte : seed) byte = 'A';
    KASSERT(AddressSpace::InitializeUserPage(pd, final_page, seed, PAGE_SIZE));
    KASSERT(AddressSpace::InitializeUserPage(pd, split, seed, PAGE_SIZE));
    seed[0] = 17;
    KASSERT(AddressSpace::InitializeUserPage(pd, writable, seed, PAGE_SIZE));
    seed[0] = 23;
    seed[PAGE_SIZE - 1] = 0;
    KASSERT(AddressSpace::InitializeUserPage(pd, read_only, seed, PAGE_SIZE));
    const auto size = (uint32_t)kos_ring3_uaccess_end - (uint32_t)kos_ring3_uaccess_begin;
    KASSERT(size > 0 && size < PAGE_SIZE);
    KASSERT(AddressSpace::InitializeUserPage(pd, code, kos_ring3_uaccess_begin, size));
    const auto tid = g_scheduler->CreateUserTask(pd, code, stack + PAGE_SIZE, "ring3-uaccess", false, affinity::kCpu0);
    auto* task = g_scheduler->FindTask(tid);
    KASSERT(task);
    const auto id = task->GetId();
    for (unsigned attempt = 0; attempt < 30 && !uaccess_passed; ++attempt)
        SchedulerAPI::SleepThread(40);
    KASSERT(uaccess_passed && g_scheduler->IsAlive(id));
    KASSERT(g_scheduler->KillTask(id));
    g_scheduler->ReapZombies();
    AddressSpace::Release(foreign);
    KASSERT(AddressSpace::Count() == spaces);
    kos::console::Logger::Log("ring3-uaccess: bounds + pages + ownership + strings PASS");
}
