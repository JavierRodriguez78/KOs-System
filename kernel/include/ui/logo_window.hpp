#pragma once

// The KOs logo in a window of its own (`logo32`). Drawing straight to the
// framebuffer does not last on the desktop: the compositor paints over it on
// the next frame. This window is painted with everything else.

#include <common/types.hpp>

namespace kos { namespace ui { namespace logowin {

// Asks for the window, from any thread: builds the picture first (in the
// caller's thread, so the desktop never waits for it). False when there is
// no graphical desktop.
bool Open();

// Window manager tick: create or raise the window when asked.
void Service();

}}}
