#pragma once
#include <common/types.hpp>

namespace kos::console {
    // Kernel-only coordinator, called after the manifest image is verified.
    common::int32_t RunInstalledUserHello(const common::uint8_t* image, common::uint32_t bytes,
        common::uint32_t argc, const char* const* argv, common::int32_t terminal,
        char* output, common::uint32_t capacity, common::int32_t* code, bool foreground);
}
