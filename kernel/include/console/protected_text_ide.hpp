#pragma once
#include <common/types.hpp>

namespace kos::console {
    // Trusted VGA frontend only. Compiled programs and kcc-user run separately in CPL3.
    bool RunProtectedTextIde(common::int32_t argc, const common::int8_t* const* argv);
}
