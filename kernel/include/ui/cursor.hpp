#ifndef KOS_UI_CURSOR_HPP
#define KOS_UI_CURSOR_HPP

#include <common/types.hpp>

namespace kos { namespace ui {

enum class CursorStyle : kos::common::uint8_t {
    Crosshair = 0,
    Triangle  = 1
};

// Set the active cursor style (affects next frame rendering)
void SetCursorStyle(CursorStyle s);
CursorStyle GetCursorStyle();

// Render the cursor using the compositor; expects mouse state already updated.
// Called late in the frame after all windows and terminal content so cursor stays on top.
// Skipped when the GPU composes a hardware cursor.
void RenderCursor();

// Arrow cursor as ARGB pixels (alpha 0 = transparent) for hardware cursors.
constexpr kos::common::uint32_t kCursorImageW = 12;
constexpr kos::common::uint32_t kCursorImageH = 18;
void BuildCursorImage(kos::common::uint32_t* argb,
                      kos::common::uint32_t& hot_x, kos::common::uint32_t& hot_y);

}}

#endif // KOS_UI_CURSOR_HPP
