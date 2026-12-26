# Graphics API for applications (`<kos/gfx.h>`)

Status: **the 2D API is complete (#5–#9)**: windows open and close,
frames are presented, and keyboard, focus and close events are delivered.
Since ABI 2 windows can also get mouse events (see "Mouse"), since ABI 3
the mouse wheel, and since ABI 4 a window can open maximized (see
"Maximized windows").
`gfxdemo` shows it working, and `player` uses the mouse. The CPU 3D renderer built on top of it is
described in [gfx3d.md](gfx3d.md) (#10–#15).
Tracking issue: #4.

An ELF32 program opens a window, draws into a pixel buffer it owns, hands the
buffer to the desktop and reads keyboard, focus and close events. The 3D
renderer planned in #10–#15 is a library linked into the program that
presents through this same API; the kernel gets no rasterizer.

## What is public

Only `kernel/include/kos/gfx.h`. It needs nothing but `<lib/libc/stdint.h>`;
no compositor, window-manager or framebuffer type is visible to programs.
Programs get:

| Function | Purpose |
|---|---|
| `kos_gfx_open(desc, &win)` | open a window with a client area of `width × height` |
| `kos_gfx_present(win, surface)` | copy one frame from the program's buffer into the window |
| `kos_gfx_next_event(win, &ev, timeout_ms)` | take the next event of one window, or of any (`KOS_GFX_NO_WINDOW`) |
| `kos_gfx_close(win)` | close the window and free what the desktop holds for it |

## Handles

`kos_gfx_window_t` is an opaque 32-bit value; `0` (`KOS_GFX_NO_WINDOW`) is
never valid. Programs must not interpret it. A handle is valid only in the
process that opened the window and until `kos_gfx_close()`. A closed handle,
or another process's handle, returns `KOS_GFX_E_HANDLE`, even if a new window
took the same internal slot (handles carry a generation counter).

Windows still open when a process ends are closed for it.

## How it is built

- Programs reach the backend (`kernel/src/ui/app_gfx.cpp`) through four
  entries appended to the syscall table. The backend keeps a table of 8
  window slots for the whole desktop (the window framework holds 16 windows
  and the desktop uses several), shared under a spinlock by program threads
  on any CPU and the window manager.
- A process is its address space: each window records the one that opened it
  and the opening thread. `kos_gfx_open` reserves a slot, allocates the
  window's surface (black) and waits up to 2 s for the window manager to
  create the desktop window, which gets the focus. Program threads never call
  the window framework; only the window manager's thread does, in
  `appgfx::Service()` on each tick. That boundary is where an IPC backend
  would go later.
- `kos_gfx_close` invalidates the handle at once; the window manager removes
  the window and frees the surface on its next tick.
- When a program ends, the ELF loader's exit hook closes the windows of its
  address space. If the thread that opened a window is killed, the window
  manager notices it is gone and closes the window too.
- The close button does not destroy an application window: it queues a
  `CLOSE` event and the window stays until the program closes it. Components opt in to this with
  `IUIComponent::OnCloseRequested()`.
- Application windows have a fixed size (no resize or maximize). The window
  frame adds 2 pixels to the width and the title bar plus 2 to the height.

- Keyboard: the driver hands every scancode byte (press and release) to
  `appgfx::OnScancode`, which only stores it in a small ring (safe in the
  interrupt). On each tick the window manager follows the desktop focus
  (sending `KEY_UP` for held keys and `FOCUS_OUT` to the window that lost it,
  `FOCUS_IN` to the new one) and turns the stored scancodes into events for
  the focused window. The character translation the shell uses is not
  touched.

## Demo: `gfxdemo`

`kernel/application/gfxdemo.c` is built like every program in
`kernel/application/` (`add_app(gfxdemo)` in `kernel/cmake/CMakeLists.txt`)
and lands in `/bin/gfxdemo.elf` on the data disk. Run it from a terminal on
the desktop:

| Command | What it does |
|---|---|
| `gfxdemo` | opens one 320×200 window |
| `gfxdemo 2` | opens two windows ("gfxdemo A" and "gfxdemo B"), to try focus changes |

Expected result:

- Each window shows a dark grid with a square in the middle (orange in A,
  blue in B). The frame is **green** while the window has the keyboard and
  **grey** when it does not; the newest window starts with the focus.
- Holding an arrow key moves the focused window's square at 120 pixels per
  second and lights the bar on that edge; releasing the key stops it.
- Clicking the other window while an arrow is held stops the first square
  at once (the desktop releases the key for it) and moves the green frame.
- <kbd>Esc</kbd> or the close button closes a window. When the last one is
  closed the program prints a summary and the terminal prompt returns:

  ```text
  gfxdemo: closed cleanly. frames 55, key downs 4 (+0 repeats), key ups 3,
  focus in 3 / out 2, close requests 1, overflows 0
  ```

- In text mode it prints `gfxdemo: needs the graphical desktop (this is text
  mode)` and exits with 1; the system boots and works as before.

It needs no 3D GPU: it runs with plain VGA/VBE (`-vga std`) as well as the
VMware SVGA backend.

Checked in QEMU (headless, keys and clicks injected over QMP, squares found
by colour in screenshots): holding Right moved B's square ~120 px/s with its
bar lit and stopped on release; holding Up and clicking A stopped B's square
(identical positions one second apart, no stuck key) and swapped the frame
colours; Left moved A's square; Esc closed A, the close button closed B and
the summary above was printed.

## Testing

`gfxtest` (in `/bin`) checks the API and prints a PASS/FAIL line per check:
presenting packed and padded rows and the exact minimum length; refusing a
short length, bad strides, a stride that overflows 32 bits, a buffer that
wraps past 4 GiB, an unmapped or misaligned buffer, a size different from the
window and an unknown format; two windows open with different handles; bad
descriptions are refused; a child process (`gfxtest child H`) cannot use the
parent's handle; a closed handle and made-up handles are refused; the
per-process limit holds; window B is left open on purpose and must vanish
when the program exits. `gfxtest hold` waits 5 s before exiting, to look at
the windows. In text mode it checks that `open` returns
`KOS_GFX_E_UNAVAILABLE`.

It also checks that `next_event` with `timeout_ms = 0` returns at once, that
a 200 ms timeout waits 200 ms, and refuses a null event pointer.

`gfxtest keys` opens windows "keys A" and "keys B" (the focused one is green)
and logs every event to the terminal and to `/home/gfxkeys.log` until both
are closed with their close buttons. Pressing `s` in a window makes it stop
reading events for 5 s, so the queue can be overflowed. Checked in QEMU by
injecting keys: a held arrow (one `KEY_DOWN`, `REPEAT`s, one `KEY_UP`),
Shift+a (`text` 'A', `mods` 1), changing focus while an arrow is held (the
old window gets `KEY_UP` then `FOCUS_OUT`, the new one only `FOCUS_IN`), 90
presses while stalled (62 delivered, then `OVERFLOW` with count 28, and the
final `KEY_UP` kept) and `CLOSE` from both close buttons.

`gfxtest pattern` shows a 320×200 pattern with padded rows for 6 s: eight
bars (white, yellow, cyan, green, magenta, red, blue, black) over the top
half and a red ramp from black (row 100) to full red (row 199). The row
padding is green and the program fills its buffer with green right after
presenting: no green may appear in the window.

## Return codes

| Code | Value | Meaning |
|---|---|---|
| `KOS_GFX_OK` | 0 | success (`next_event` returns 1 for "one event", 0 for "none") |
| `KOS_GFX_E_INVALID` | -1 | bad argument: null pointer, wrong `struct_size`, size out of range, bad stride or length |
| `KOS_GFX_E_UNAVAILABLE` | -2 | no graphical desktop (the system booted in text mode) |
| `KOS_GFX_E_NO_MEMORY` | -3 | the desktop could not allocate the window's surface |
| `KOS_GFX_E_LIMIT` | -4 | the process already has `KOS_GFX_MAX_WINDOWS` windows, or the desktop is full |
| `KOS_GFX_E_HANDLE` | -5 | stale handle, or a window of another process |
| `KOS_GFX_E_UNSUPPORTED` | -6 | unknown pixel format, flag or newer `abi_version` |

Codes may be appended later. Treat any other negative value as a failure.

## Limits

| Constant | Value |
|---|---|
| `KOS_GFX_MAX_WIDTH × KOS_GFX_MAX_HEIGHT` | 1280 × 800 client pixels (the desktop's largest mode; 1024 × 768 before ABI 4) |
| `KOS_GFX_MAX_WINDOWS` | 4 open windows per process |
| `KOS_GFX_TITLE_MAX` | 48 bytes, NUL included |
| `KOS_GFX_EVENT_QUEUE` | 64 queued events per window |

## Pixels: XRGB8888

`KOS_GFX_FORMAT_XRGB8888` is the only format. Each pixel is a little-endian
`uint32_t` `0x00RRGGBB` (bytes in memory: B, G, R, X); the top byte is
ignored. `KOS_GFX_RGB(r, g, b)` builds one.

A frame is described by `kos_gfx_surface_t`:

- `width`, `height` — must equal the window's client size.
- `stride` — bytes from the start of one row to the next; at least
  `width * 4` and a multiple of 4. Rows may be padded.
- `length` — bytes readable from `pixels`; at least
  `stride * (height - 1) + width * 4` (the last row needs no padding).
- `pixels` — first pixel of the top row, 4-byte aligned.

The desktop checks every field, with 64-bit arithmetic so nothing can
overflow, **before** reading a pixel: the size must match the window, the
stride and length must cover every row, the buffer may not wrap past 4 GiB
and every page of it must be mapped in the program's address space. A bad
surface returns `KOS_GFX_E_INVALID` (`KOS_GFX_E_UNSUPPORTED` for an unknown
format) and leaves the window as it was.

### Ownership

The program owns its buffer. The desktop reads it only during
`kos_gfx_present()` and copies the pixels into a surface of its own: it never
keeps the pointer. As soon as the call returns the program may draw the next
frame into the same buffer or free it; the frame already delivered does not
change. Programs never get a pointer to the framebuffer or to the desktop's
surface. The window is black until the first `present`.

Each window holds two frames in the desktop: `present` copies into the back
one (setting the ignored top byte opaque) and then swaps them, so the screen
never shows a half-copied frame. Presents to the same window from several
threads take turns. The compositor draws one window pixel per screen pixel
(it has no scaling), and the client area is exactly the surface size.

Surface memory comes from the kernel heap and is limited to 32 MiB for all
programs together (two frames per window; a full 1024×768 window takes
6 MiB). Opening a window beyond that returns `KOS_GFX_E_NO_MEMORY`.

## Events

`kos_gfx_event_t` is 32 bytes. `type` is one of:

| Type | Meaning |
|---|---|
| `KEY_DOWN` | key pressed; repeated while held, with `KOS_GFX_EVF_REPEAT` in `flags` |
| `KEY_UP` | key released |
| `FOCUS_IN` | the window now receives the keyboard |
| `FOCUS_OUT` | the window lost the keyboard; a `KEY_UP` was queued first for every key it still had down, so no key stays stuck |
| `CLOSE` | the user asked to close (close button); the window stays open until the program calls `kos_gfx_close()` |
| `OVERFLOW` | the queue was full; `count` events were dropped before this one |
| `MOUSE_DOWN` | a mouse button pressed over the client area (ABI 2) |
| `MOUSE_UP` | that button released, wherever the pointer is (ABI 2) |
| `MOUSE_MOVE` | the pointer moved (ABI 2) |
| `MOUSE_WHEEL` | the wheel turned over the client area (ABI 3) |
| `RESIZE` | the client area's size, `KOS_GFX_RESIZE_W(ev)` × `KOS_GFX_RESIZE_H(ev)` (ABI 4): the first event of a maximized window |

Key events go only to the focused window, and keys typed in a program's
window are not offered to other programs or to the shell. `key` is a `KOS_GFX_KEY_*` code for
special keys, or the ASCII code of the key's unshifted character (`'a'`,
`'1'`); `text` holds the character it produces with the current modifiers
(`'A'`, `'!'`) or 0. `modifiers` has `KOS_GFX_MOD_SHIFT/CTRL/ALT`. `time_ms`
is the uptime when the event happened, on the same clock as
`kos_uptime_ms()`. `key` names the key by its place on a US keyboard;
`text` follows the desktop's [keyboard layout](keyboard.md) (ES by default,
or US), AltGr included. Ctrl+letter produces 1..26 in `text`.

Holding a key repeats it: the keyboard itself sends the key again, and the
desktop marks every `KEY_DOWN` of a key that is already down with
`KOS_GFX_EVF_REPEAT`. No timer runs for it.

### Mouse

Mouse events go only to windows opened with `abi_version` 2 or later, so
programs built before ABI 2 never see an event type they do not know.

- **Press:** a press over the client area gives `MOUSE_DOWN`. A press on
  the title bar or the frame is the desktop's (moving or focusing the
  window).
- **Holding a button:** after a press the window holds the mouse until its
  buttons are released. It gets every `MOUSE_MOVE` and the `MOUSE_UP` even
  outside its area, so a program can drag a slider past its end.
- **No button held:** `MOUSE_MOVE` comes only while the pointer is over the
  client area.
- **Pointer fields:** the pointer travels in the key fields. Read it with
  the macros:

  | Macro | Field | Meaning |
  |---|---|---|
  | `KOS_GFX_MOUSE_X(ev)`, `KOS_GFX_MOUSE_Y(ev)` | `key`, `text` | position from the client area's top-left pixel, signed; may be outside the area while a button is held |
  | `KOS_GFX_MOUSE_BUTTON(ev)` | `flags` | `DOWN`/`UP`: the button that changed (`KOS_GFX_BUTTON_LEFT`, `RIGHT`, `MIDDLE`) |
  | `KOS_GFX_MOUSE_BUTTONS(ev)` | `count` | the buttons held after the event |
  | `KOS_GFX_WHEEL(ev)` | `flags` | `MOUSE_WHEEL`: notches, signed; > 0 when the wheel turned away from the user (scroll up), < 0 towards the user (scroll down) |

- **Wheel (ABI 3):** windows opened with `abi_version` 3 or later get
  `MOUSE_WHEEL` while the pointer is over their client area, focused or
  not. The desktop's own windows scroll with it too (see
  [mouse.md](mouse.md)).

- **Moves are merged:** a `MOUSE_MOVE` replaces one still waiting at the
  end of the queue. When the queue is full, moves are dropped without
  being counted.

In the desktop, `AppWindowComponent::OnInputEvent` (`src/ui/app_gfx.cpp`)
turns the window manager's mouse events into these. The window manager
asks `appgfx::MouseCapture()` which window holds the mouse before its own
hit test.

### Queue

Each window has a bounded queue of `KOS_GFX_EVENT_QUEUE` (64) events. When it
is full, only `KEY_DOWN` events are dropped (and counted), and `MOUSE_MOVE`
and `MOUSE_WHEEL` (not counted). `KEY_UP`, `MOUSE_DOWN/UP`, `FOCUS_*` and `CLOSE` are never
lost: each takes the place of the oldest queued `KEY_DOWN` or `MOUSE_MOVE`, so a program always learns that a key was released, that
it lost focus or that it should close. The count of dropped events comes as
an `OVERFLOW` event: queued in order before the next event once there is
room again, or returned when the program has taken everything else.

### Waiting

`timeout_ms = 0` returns at once and never blocks. With
`KOS_GFX_NO_WINDOW` the oldest event of all the process's windows comes
first. A positive timeout sleeps
the calling thread (not the desktop) until an event arrives or the time runs
out. The desktop only appends to queues; it never waits for a program, so a
program that stops reading events cannot freeze it.

## Maximized windows

With `desc.flags = KOS_GFX_WINDOW_MAXIMIZED` (and `abi_version` 4 or later)
the window fills the desktop's work area: the screen less the taskbar, its
title bar and close button still shown. `desc.width × desc.height` is then
the largest client area the program is ready to draw, not the size: the
desktop chooses the work area less the window frame, at most that. The size
chosen is the window's first event, `KOS_GFX_EVENT_RESIZE`, and every present
must match it. Any other flag is refused with `KOS_GFX_E_UNSUPPORTED`, so a
program can fall back to a window of its own size on an older desktop.

Ring 3 programs (`kos/user_media.h`) keep windows of at most
`KOS_USER_GFX_WIDTH × KOS_USER_GFX_HEIGHT` (320 × 240), except maximized
ones, up to `KOS_GFX_MAX_WIDTH × KOS_GFX_MAX_HEIGHT`. KOs Browser opens
this way.

```c
kos_gfx_window_desc_t d = { sizeof d, KOS_GFX_ABI_VERSION, KOS_GFX_MAX_WIDTH, KOS_GFX_MAX_HEIGHT,
                            KOS_GFX_FORMAT_XRGB8888, KOS_GFX_WINDOW_MAXIMIZED, "big" };
kos_gfx_event_t ev;
if (kos_gfx_open(&d, &win) == KOS_GFX_OK && kos_gfx_next_event(win, &ev, 2000) == 1 &&
    ev.type == KOS_GFX_EVENT_RESIZE) {
    width = KOS_GFX_RESIZE_W(ev); height = KOS_GFX_RESIZE_H(ev);
}
```

## ABI and compatibility

- 32-bit x86, ELF32, cdecl, `int32_t` returns. Programs call the API through
  the kernel's syscall table at `0x00100000`; the four entries are appended
  to it, never inserted.
- Structure sizes and field offsets are fixed and checked at build time by
  `kernel/tests/gfx_abi_check.c` (target `gfx_abi_check`) and by
  `_Static_assert`s in the header itself on i386.
- Changes are **append-only**: new fields go at the end of a structure, new
  constants get new values, nothing is reordered, resized or redefined.
- Every input structure starts with `struct_size`. The desktop reads only the
  fields that fit in the size the program built against and treats missing
  ones as 0, so old programs keep working when a structure grows.
- `desc.abi_version` is `KOS_GFX_ABI_VERSION` at build time (4 today). The
  desktop accepts every version up to its own and returns
  `KOS_GFX_E_UNSUPPORTED` for a newer one.
- ABI 2 added the mouse events. The event structure did not change: mouse
  events reuse its fields, and only windows opened with version 2 get them.
- ABI 4 added `KOS_GFX_WINDOW_MAXIMIZED`, `KOS_GFX_EVENT_RESIZE` and raised
  the size limit to 1280 × 800; only maximized windows get `RESIZE`.

## Not in scope

- Programs still run in ring 0. The API organises access to the screen; it is
  not a security boundary.
- No mouse wheel, no window resizing by the program, no transparency.
- No OpenGL, Vulkan, shaders or GPU 3D. The backend is reached by a direct
  call today and is meant to be replaceable by IPC later without changing
  this header.

## Example

```c
#include <kos/gfx.h>

static uint32_t frame[320 * 200];

int main(void) {
    kos_gfx_window_desc_t d = { sizeof d, KOS_GFX_ABI_VERSION, 320, 200,
                                KOS_GFX_FORMAT_XRGB8888, 0, "Demo" };
    kos_gfx_window_t w;
    if (kos_gfx_open(&d, &w) != KOS_GFX_OK) return 1;   /* text mode: -2 */

    kos_gfx_surface_t s = { sizeof s, KOS_GFX_FORMAT_XRGB8888, 320, 200,
                            320 * 4, sizeof frame, frame };
    for (;;) {
        /* ... draw into frame ... */
        kos_gfx_present(w, &s);
        kos_gfx_event_t ev;
        while (kos_gfx_next_event(w, &ev, 0) > 0)
            if (ev.type == KOS_GFX_EVENT_CLOSE) { kos_gfx_close(w); return 0; }
    }
}
```

### Right-click menus in applications

Use ABI 2 and `KOS_GFX_EVENT_MOUSE_DOWN` with
`KOS_GFX_MOUSE_BUTTON(ev) == KOS_GFX_BUTTON_RIGHT`. The app receives the button
that changed, not a guess based on other buttons held at the time. The desktop
keeps the click for the topmost window's client area under the pointer (or an
app's existing pointer capture). Empty desktop and the taskbar do not click
through to the focused app. ABI 1 still receives no pointer events.

Use the client coordinates to place and draw your own menu. The optional
[`<kos/context_menu.h>`](../include/kos/context_menu.h) helpers clamp the menu to
the surface and match a left release to the row where it began. You decide the
labels, paint with your app, and act on the returned row index. Esc dismisses
the example menu without closing the window.

Try `gfxdemo`: right-click its client area and choose **Center square**,
**Change color**, or **Close window**. A right-click on the empty desktop instead
offers Terminal, Files, IDE and Applications. Use left-click or the arrow keys
and Enter to select, or Esc or an outside click to dismiss.

Run `cmake --build build --target context-menu-test` (after configuring
`build`) to verify menu hit-testing and clicks in QEMU using a disposable
copy of the FAT disk template.
