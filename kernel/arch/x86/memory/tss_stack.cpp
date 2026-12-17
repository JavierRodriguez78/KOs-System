#include <arch/x86/memory/tss.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <memory/paging.hpp>
#include <memory/pmm.hpp>
#include <common/panic.hpp>

namespace kos::arch::x86::tss {
namespace {
    using kos::memory::Paging;
    using kos::memory::PMM;
    // Dedicated kernel virtual range; each slot starts with an unmapped page.
    constexpr uint32_t kBase = 0xD7800000u;
    constexpr uint32_t kSlots = 128;
    constexpr uint32_t kSlotBytes = PAGE_SIZE + kEntryStackBytes;
    static_assert(kEntryStackBytes % PAGE_SIZE == 0);
    smp::SpinLock lock;
    bool used[kSlots];

    void release_pages(uint32_t base, uint32_t bytes) {
        while (bytes) {
            bytes -= PAGE_SIZE;
            const auto va = base + bytes;
            const auto pa = Paging::GetPhys(va);
            KASSERT(pa != 0);
            Paging::UnmapPage(va);
            PMM::FreeFrame(pa);
        }
    }
}

uint32_t AllocateEntryStack() {
    const auto flags = smp::SpinLockIrqSave(lock);
    for (uint32_t slot = 0; slot < kSlots; ++slot) {
        if (used[slot]) continue;
        const uint32_t guard = kBase + slot * kSlotBytes;
        bool occupied = false;
        for (uint32_t off = 0; off < kSlotBytes; off += PAGE_SIZE)
            if (Paging::GetFlags(guard + off) & Paging::Present) occupied = true;
        if (occupied) continue;
        const uint32_t base = guard + PAGE_SIZE;
        uint32_t mapped = 0;
        for (; mapped < kEntryStackBytes; mapped += PAGE_SIZE) {
            const auto pa = PMM::AllocFrame();
            if (!pa) break;
            const auto va = base + mapped;
            Paging::MapPage(va, pa, Paging::Present | Paging::RW);
            if (Paging::GetPhys(va) != pa) { PMM::FreeFrame(pa); break; }
            auto* p = reinterpret_cast<volatile uint32_t*>(va);
            for (uint32_t i = 0; i < PAGE_SIZE / sizeof(uint32_t); ++i) p[i] = 0;
        }
        if (mapped == kEntryStackBytes) {
            used[slot] = true;
            smp::SpinUnlockIrqRestore(lock, flags);
            return base + mapped;
        }
        release_pages(base, mapped);
        break;
    }
    smp::SpinUnlockIrqRestore(lock, flags);
    return 0;
}

void FreeEntryStack(uint32_t top) {
    if (!top) return;
    KASSERT(top > kBase && top <= kBase + kSlots * kSlotBytes);
    KASSERT((top - kBase) % kSlotBytes == 0);
    const auto slot = (top - kBase) / kSlotBytes - 1;
    const auto flags = smp::SpinLockIrqSave(lock);
    KASSERT(used[slot]);
    release_pages(top - kEntryStackBytes, kEntryStackBytes);
    used[slot] = false;
    smp::SpinUnlockIrqRestore(lock, flags);
}
}
