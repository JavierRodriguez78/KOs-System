#ifndef KOS_UI_DESKTOP_ICONS_HPP
#define KOS_UI_DESKTOP_ICONS_HPP

#include <common/types.hpp>
#include <graphics/compositor.hpp>

// Shortcuts on the desktop background: a picture and a name per application.
// They are drawn under every window. Only the window manager's thread uses this.
namespace kos { namespace ui { namespace desktop_icons {

constexpr kos::common::uint32_t kMaxIcons = 16;

void Clear();
// `icon` is the Icon= value of the .desktop file: the name of a built-in
// picture, with or without an extension. An unknown one shows a tile with the
// first letter of `name`.
void Add(const char* name, const char* icon);

// Place them in columns from the top left corner of `area`.
void Layout(const kos::gfx::Rect& area);
// Width of those columns (0 without icons).
kos::common::uint32_t Width();

void Render();

// Index (in Add order) of the icon at a point, or -1.
kos::common::int32_t HitTest(kos::common::int32_t x, kos::common::int32_t y);

// Pointer over icon `index` (-1: none).
void Hover(kos::common::int32_t index);
// Left button pressed on icon `index` (-1: elsewhere, which deselects).
// True on the second press of a double click.
bool Press(kos::common::int32_t index, kos::common::uint32_t now_ms);

}}}

#endif
