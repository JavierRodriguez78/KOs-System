#pragma once
#include <common/types.hpp>
namespace kos::process {
    // All kernel and user tasks share one monotonically increasing identity
    // space; the high bit belongs to the public isolated PID namespace.
    // Permanently refuse allocation at exhaustion, never wrap or recycle.
    constexpr kos::common::uint32_t AllocateFreshTaskId(kos::common::uint32_t& next) {
        if (!next || next >= 0x80000000u) return 0;
        return next++;
    }
}
