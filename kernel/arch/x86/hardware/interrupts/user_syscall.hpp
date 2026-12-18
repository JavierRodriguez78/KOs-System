#pragma once
#include <common/types.hpp>

namespace kos::arch::x86::hardware::interrupts {
    // Returns the kernel-side frame the stub must resume.
    kos::common::uint32_t DispatchUserSyscall(kos::common::uint32_t esp);
}
