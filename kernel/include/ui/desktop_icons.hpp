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
// first letter of `name`. `category` (X-KOS-Category) is the type the icons
// can be sorted by.
void Add(const char* name, const char* icon, const char* category);

// The icons sit in a grid of cells over `area`, from its top left corner.
// Icons with a cell of their own keep it (if it is in the area and free);
// the others take the free cells column by column, in Add order.
void Layout(const kos::gfx::Rect& area);
// Width of the columns at the left that hold icons, up to the first empty
// one (0 without icons): what new windows leave free.
kos::common::uint32_t Width();

// Puts icon `index` in a cell before Layout (a saved position).
void PlaceAt(kos::common::uint32_t index, kos::common::int32_t col, kos::common::int32_t row);

enum class SortKey : kos::common::uint8_t { Name, Type };
// Arranges every icon again in columns, sorted (Type: category, then name).
void Sort(SortKey key);

// The positions as text, one "col row name" line per icon, and back. Apply
// places the icons whose names it finds; call Layout after it.
kos::common::uint32_t Format(char* out, kos::common::uint32_t size);
void Apply(const char* text, kos::common::uint32_t len);

void Render();

// The picture of the icon named `name`, shrunk to a `size` x `size` square
// with its corner at (x, y): the applications menu shows it next to the
// name. False (nothing drawn) without such an icon. `size` is 8 to 36.
bool DrawSmall(const char* name, kos::common::uint32_t x, kos::common::uint32_t y, kos::common::uint32_t size);
// Whether DrawSmall has an icon for `name`.
bool Has(const char* name);

// Index (in Add order) of the icon at a point, or -1.
kos::common::int32_t HitTest(kos::common::int32_t x, kos::common::int32_t y);

// Pointer over icon `index` (-1: none).
void Hover(kos::common::int32_t index);
// Left button pressed on icon `index` (-1: elsewhere, which deselects).
// True on the second press of a double click.
bool Press(kos::common::int32_t index, kos::common::uint32_t now_ms);

// Moving an icon with the mouse: a press on it, then motion with the button
// held. Under 4 pixels it is still a click.
void BeginDrag(kos::common::int32_t index, kos::common::int32_t x, kos::common::int32_t y);
// True once the icon follows the pointer (the drag has started)
bool DragMove(kos::common::int32_t x, kos::common::int32_t y);
// Button up: the icon goes to the nearest cell, trading places with the
// icon there. True if an icon moved.
bool EndDrag(kos::common::int32_t x, kos::common::int32_t y);
// A press on an icon has not been released yet
bool DragPending();
bool Dragging();

}}}

#endif
