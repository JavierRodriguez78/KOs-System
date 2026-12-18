#pragma once
#include <common/types.hpp>

namespace kos::arch::x86::hardware::interrupts {
    using kos::common::uint32_t;
    // interruptstubs.s always supplies an error word. Only a privilege
    // change adds the final two words, which are never read for CPL0.
    struct InterruptFrame {
        uint32_t gs, fs, es, ds;
        uint32_t edi, esi, ebp, esp_dump, ebx, edx, ecx, eax;
        uint32_t vector, error, eip, cs, eflags;
        bool FromUser() const { return (cs & 3u) == 3u; }
    };
    struct UserInterruptFrame {
        InterruptFrame base;
        uint32_t esp, ss;
    };
    static_assert(sizeof(InterruptFrame) == 17 * sizeof(uint32_t));
    static_assert(sizeof(UserInterruptFrame) == 19 * sizeof(uint32_t));
    static_assert(__builtin_offsetof(InterruptFrame, vector) == 48);
    static_assert(__builtin_offsetof(InterruptFrame, cs) == 60);
}
