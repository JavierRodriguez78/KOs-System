#pragma once

// QEMU's firmware configuration device (fw_cfg), I/O port interface: lets
// the host hand small named files to the guest with
//   -fw_cfg name=opt/<vendor>/<name>,string=<text>
// Used for opt-in test hooks (the audio self-test, #33). On anything that
// is not QEMU the signature does not match and nothing is found.

#include <common/types.hpp>

namespace kos { namespace drivers { namespace qemu {

// True when the fw_cfg device answers with the "QEMU" signature.
bool FwCfgPresent();

// Copy the file `name` into buf (at most max - 1 bytes, NUL-terminated).
// Returns the file size, or -1 when absent. A larger file is truncated.
kos::common::int32_t FwCfgRead(const char* name, char* buf, kos::common::uint32_t max);

}}} // namespace
