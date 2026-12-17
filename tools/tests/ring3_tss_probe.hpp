#pragma once
#include <arch/x86/memory/tss.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/paging.hpp>
#include <console/logger.hpp>
#include <process/thread.h>
#include <common/panic.hpp>

extern "C" {
    volatile uint32_t kos_tss_probe_frame_va;
    volatile uint32_t kos_tss_probe_frame[5];
    void kos_tss_probe_enter(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
}

static void RunRing3TssProbe(uint32_t cpu, uint16_t selector,
                           const kos::arch::x86::tss::TaskState& tss) {
    namespace ts = kos::arch::x86::tss;
    namespace smp = kos::arch::x86::smp;
    using kos::memory::AddressSpace;
    using kos::memory::Paging;

    // APs run this before reporting online, and are started sequentially.
    // Local IRQs stay masked across both controlled CPL3 probes.
    static smp::SpinLock lock;
    const auto flags = smp::SpinLockIrqSave(lock);
    uint16_t tr;
    asm volatile("str %0" : "=r"(tr));
    KASSERT(tr == selector && tss.ss0 == ts::kKernelData);
    KASSERT(tss.io_map_base == sizeof(tss) && Paging::WriteProtectionEnabled());
    KASSERT(smp::CurrentCpu() == cpu);

    struct Gdtr { uint16_t limit; uint32_t base; } __attribute__((packed));
    Gdtr gdtr;
    asm volatile("sgdt %0" : "=m"(gdtr));
    KASSERT(gdtr.limit >= tr + 7);
    const auto* descriptors = reinterpret_cast<const uint64_t*>(gdtr.base);
    const uint64_t d = descriptors[tr / 8];
    const uint32_t base = ((d >> 16) & 0xFFFFFFu) | ((d >> 32) & 0xFF000000u);
    KASSERT(base == reinterpret_cast<uint32_t>(&tss));
    KASSERT(((d >> 40) & 0xFFu) == 0x8B && (d & 0xFFFFu) == sizeof(tss) - 1);
    KASSERT(((d >> 48) & 0xF0u) == 0);
    KASSERT(((descriptors[ts::kUserCodeIndex] >> 40) & 0xFEu) == 0xFA);
    KASSERT(((descriptors[ts::kUserDataIndex] >> 40) & 0xFEu) == 0xF2);

    constexpr uint32_t user_code = AddressSpace::kProgramBase;
    constexpr uint32_t user_stack = user_code + PAGE_SIZE;
    constexpr uint32_t user_top = user_stack + PAGE_SIZE;
    const uint8_t payload[] = {0xCD, 0x80};  // INT to the test-only gate
    const auto pd = AddressSpace::CreateUser();
    KASSERT(pd && AddressSpace::MapUserPages(pd, user_code, 1, false));
    KASSERT(AddressSpace::MapUserPages(pd, user_stack, 1, true));
    KASSERT(AddressSpace::InitializeUserPage(pd, user_code, payload, sizeof(payload)));

    kos::process::Thread a, b;
    KASSERT(a.PrepareEntryStack() && b.PrepareEntryStack());
    KASSERT(a.EntryStackTop() != b.EntryStackTop());
    const kos::process::Thread* threads[] = {&a, &b};
    for (const auto* thread : threads) {
        const auto top = thread->EntryStackTop();
        const auto start = top - ts::kEntryStackBytes;
        KASSERT(AddressSpace::EffectiveFlags(pd, start - PAGE_SIZE) == 0);
        for (auto page = start; page < top; page += PAGE_SIZE)
            KASSERT(AddressSpace::EffectiveFlags(pd, page) == (Paging::Present | Paging::RW));
        smp::SetEntryThread(thread);
        KASSERT(tss.esp0 == top);
        kos_tss_probe_frame_va = 0;
        kos_tss_probe_enter(pd, user_code, user_top, ts::kUserCode, ts::kUserData);
        KASSERT(kos_tss_probe_frame_va == top - 5 * sizeof(uint32_t));
        KASSERT(kos_tss_probe_frame[0] == user_code + sizeof(payload));
        KASSERT((kos_tss_probe_frame[1] & 0xFFFF) == ts::kUserCode);
        KASSERT((kos_tss_probe_frame[2] & 0x3200u) == 0);
        KASSERT(kos_tss_probe_frame[3] == user_top);
        KASSERT((kos_tss_probe_frame[4] & 0xFFFF) == ts::kUserData);
    }
    smp::SetEntryThread(nullptr);
    KASSERT(tss.esp0 == 0);
    a.Cleanup();
    b.Cleanup();
    AddressSpace::Release(pd);
    char message[] = "ring3-tss: CPU 00 PASS";
    message[15] = '0' + cpu / 10;
    message[16] = '0' + cpu % 10;
    kos::console::Logger::Log(message);
    smp::SpinUnlockIrqRestore(lock, flags);
}
