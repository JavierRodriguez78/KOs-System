#pragma once
#include <common/types.hpp>

namespace kos::lib {
// KOS_SC_G3D_*: the 3D device for isolated programs
kos::common::int32_t DispatchUserGfx3d(kos::common::uint32_t op, kos::common::uint32_t a,
                                       kos::common::uint32_t b, kos::common::uint32_t c);
}
