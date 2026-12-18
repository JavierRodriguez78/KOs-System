#pragma once
#include <common/types.hpp>

namespace kos::arch::x86::tss {
    using namespace kos::common;

    // Indices 0..3 retain the boot GDT's null/unused/kernel CS/kernel DS.
    constexpr uint16_t kKernelCodeIndex = 2;
    constexpr uint16_t kKernelDataIndex = 3;
    constexpr uint16_t kKernelData = kKernelDataIndex << 3;
    constexpr uint16_t kUserCodeIndex = 4;
    constexpr uint16_t kUserDataIndex = 5;
    constexpr uint16_t kUserCode = (kUserCodeIndex << 3) | 3;
    constexpr uint16_t kUserData = (kUserDataIndex << 3) | 3;
    constexpr uint16_t kFirstGsIndex = 6;
    static_assert(kKernelData == 0x18 && (kFirstGsIndex << 3) == 0x30,
                  "interruptstubs.s uses these selectors");

    // Hardware layout for a 32-bit TSS. KOs uses only the ring-0 stack
    // and I/O-map offset; this is not a hardware task switch.
    struct TaskState {
        uint32_t previous;
        uint32_t esp0;
        uint16_t ss0;
        uint16_t reserved0;
        uint8_t unused[88];
        uint16_t trap;
        uint16_t io_map_base;
    } __attribute__((packed));
    static_assert(sizeof(TaskState) == 104);
    static_assert(__builtin_offsetof(TaskState, esp0) == 4);
    static_assert(__builtin_offsetof(TaskState, ss0) == 8);
    static_assert(__builtin_offsetof(TaskState, io_map_base) == 102);

    // One slot per opted-in thread, not shared with its ordinary run stack.
    constexpr uint32_t kEntryStackBytes = 16u * 1024u;
    uint32_t AllocateEntryStack();
    void FreeEntryStack(uint32_t top);
}
