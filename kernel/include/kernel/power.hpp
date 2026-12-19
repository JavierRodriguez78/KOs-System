#pragma once

#include <common/types.hpp>

namespace kos::kernel::power {
using namespace kos::common;

enum class Action { Restart, PowerOff };

bool IsAuthorized();
// Trusted console frontends only; returns false for unrelated commands.
bool HandleConsole(int32_t argc, const int8_t* const* argv, bool interactive = true);
// Desktop frontend calls this only after a distinct confirmation.
bool Confirmed(Action action);

}
