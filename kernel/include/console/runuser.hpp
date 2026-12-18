#pragma once
#include <common/types.hpp>

namespace kos::console {
    // Explicit built-in for the bundled user-mode pilot, not a path loader.
    void RunUserHello(common::uint32_t argc, const char* const* argv,
                      common::int32_t terminal = -1);
}
