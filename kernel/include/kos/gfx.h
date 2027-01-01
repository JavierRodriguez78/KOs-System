#ifndef KOS_GFX_H
#define KOS_GFX_H

/* KOs graphics API for applications: windows, surfaces and events.
 *
 * A program opens a window, draws into a pixel buffer it owns, hands that
 * buffer to the desktop with kos_gfx_present() and reads keyboard, focus and
 * close events with kos_gfx_next_event(). The desktop copies the pixels: it
 * never keeps the program's pointer and never exposes the framebuffer.
 *
 * This header is plain C and depends only on fixed-size integer types. It is
 * the whole public contract: no compositor or window-manager type leaks
 * through it. See kernel/docs/gfx_api.md for the full specification.
 *
 * ABI rules (ELF32, i386, cdecl):
 *   - Every structure has a fixed size and layout, checked below.
 *   - Fields and constants are only ever appended; existing ones are never
 *     reordered, resized or given a new meaning. A structure that grows keeps
 *     its old prefix, and callers say which size they built against in
 *     `struct_size`.
 *   - KOS_GFX_ABI_VERSION goes up when something is appended. The desktop
 *     accepts every version up to its own.
 *
 * Programs still run in ring 0: this API organises access to the screen, it
 * does not isolate programs from one another. */

#include <lib/libc/stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Version ------------------------------------------------------------ */

/* 2: mouse events (KOS_GFX_EVENT_MOUSE_*), for windows opened with
   abi_version >= 2 only
   3: the mouse wheel (KOS_GFX_EVENT_MOUSE_WHEEL), for windows opened with
   abi_version >= 3 only
   4: maximized windows (KOS_GFX_WINDOW_MAXIMIZED) and KOS_GFX_EVENT_RESIZE */
#define KOS_GFX_ABI_VERSION 4u

/* ---- Handles ------------------------------------------------------------ */

/* Opaque window handle. 0 is never a valid window. A handle is only valid in
   the process that opened it and until it is closed; afterwards the API
   refuses it with KOS_GFX_E_HANDLE, even if a new window reuses its slot. */
typedef uint32_t kos_gfx_window_t;

#define KOS_GFX_NO_WINDOW  0u   /* invalid handle; "any window" for next_event */

/* ---- Return codes ------------------------------------------------------- */

/* Functions return KOS_GFX_OK (0) or a positive count on success, and one of
   these negative codes on failure. New codes may be appended; treat any other
   negative value as a generic failure. */
#define KOS_GFX_OK              0
#define KOS_GFX_E_INVALID      (-1)  /* bad argument: null pointer, bad size, bad stride... */
#define KOS_GFX_E_UNAVAILABLE  (-2)  /* no graphical desktop (text mode) */
#define KOS_GFX_E_NO_MEMORY    (-3)  /* the desktop could not allocate the surface */
#define KOS_GFX_E_LIMIT        (-4)  /* too many windows for this process or the desktop */
#define KOS_GFX_E_HANDLE       (-5)  /* stale handle, or a window of another process */
#define KOS_GFX_E_UNSUPPORTED  (-6)  /* unknown pixel format, ABI version or flag */
#define KOS_GFX_E_DEVICE_LOST  (-7)  /* <kos/gfx3d.h>: the 3D device stopped working */

/* ---- Limits ------------------------------------------------------------- */

#define KOS_GFX_MAX_WIDTH         1280u  /* client area, in pixels: a 1280x800 screen */
#define KOS_GFX_MAX_HEIGHT        800u
#define KOS_GFX_MAX_WINDOWS       4u     /* open windows per process */
#define KOS_GFX_TITLE_MAX         48u    /* bytes in title[], NUL included */
#define KOS_GFX_EVENT_QUEUE       64u    /* queued events per window */

/* ---- Pixel formats ------------------------------------------------------ */

/* XRGB8888: one little-endian uint32_t per pixel, 0x00RRGGBB. The top byte
   is ignored (no transparency). In memory: B, G, R, X. */
#define KOS_GFX_FORMAT_XRGB8888   1u

#define KOS_GFX_RGB(r, g, b) \
    ((uint32_t)(((uint32_t)(r) & 0xFFu) << 16 | ((uint32_t)(g) & 0xFFu) << 8 | ((uint32_t)(b) & 0xFFu)))

/* ---- Opening a window --------------------------------------------------- */

typedef struct kos_gfx_window_desc {
    uint32_t struct_size;   /* sizeof(kos_gfx_window_desc_t) */
    uint32_t abi_version;   /* KOS_GFX_ABI_VERSION */
    uint32_t width;         /* client area, 1..KOS_GFX_MAX_WIDTH */
    uint32_t height;        /* client area, 1..KOS_GFX_MAX_HEIGHT */
    uint32_t format;        /* KOS_GFX_FORMAT_XRGB8888 */
    uint32_t flags;         /* KOS_GFX_WINDOW_*, or 0 */
    char     title[KOS_GFX_TITLE_MAX]; /* UTF-8/ASCII, NUL-terminated; truncated if not */
} kos_gfx_window_desc_t;

/* ---- Presenting pixels -------------------------------------------------- */

/* A frame the program owns. The desktop reads it during kos_gfx_present()
   only; the program may change or free the buffer as soon as the call
   returns, and that does not alter the frame already delivered. */
typedef struct kos_gfx_surface {
    uint32_t    struct_size; /* sizeof(kos_gfx_surface_t) */
    uint32_t    format;      /* must match the window's format */
    uint32_t    width;       /* must match the window's client width */
    uint32_t    height;      /* must match the window's client height */
    uint32_t    stride;      /* bytes from one row to the next: >= width * 4, multiple of 4 */
    uint32_t    length;      /* bytes readable at pixels: >= stride * (height - 1) + width * 4 */
    const void* pixels;      /* first pixel of the top row, 4-byte aligned */
} kos_gfx_surface_t;

/* Window flags (ABI 4: abi_version >= 4 only; other bits are refused).
   MAXIMIZED: the window fills the desktop's work area, title bar included,
   but its client area is never larger than desc->width x desc->height, the
   most the program is ready to draw. The size chosen comes as the first
   event, KOS_GFX_EVENT_RESIZE; every present must match it. */
#define KOS_GFX_WINDOW_MAXIMIZED  0x01u

/* ---- Events ------------------------------------------------------------- */

#define KOS_GFX_EVENT_NONE        0u
#define KOS_GFX_EVENT_KEY_DOWN    1u  /* key pressed, or auto-repeated (KOS_GFX_EVF_REPEAT) */
#define KOS_GFX_EVENT_KEY_UP      2u  /* key released */
#define KOS_GFX_EVENT_FOCUS_IN    3u  /* the window now receives the keyboard */
#define KOS_GFX_EVENT_FOCUS_OUT   4u  /* focus lost: every key still down got a KEY_UP first */
#define KOS_GFX_EVENT_CLOSE       5u  /* the user asked to close; the window stays open
                                         until the program calls kos_gfx_close() */
#define KOS_GFX_EVENT_OVERFLOW    6u  /* the queue was full and `count` KEY_DOWN events were
                                         dropped (KEY_UP, FOCUS_* and CLOSE never are) */

/* Mouse events (ABI 2): only windows opened with abi_version >= 2 get
   them. A press over the client area gives MOUSE_DOWN; from then on the
   window gets MOVE and the matching MOUSE_UP even if the pointer leaves it,
   until every button is up. Without a button held, MOVE comes while the
   pointer is over the client area. MOVE events are merged: a new one
   replaces a MOVE still waiting at the end of the queue, and they are
   dropped (not counted) when the queue is full.

   In mouse events the key fields carry the pointer instead: use the macros
   below. x and y are relative to the client area's top-left pixel; they may
   be negative or past its size while a button is held outside it. */
#define KOS_GFX_EVENT_MOUSE_DOWN  7u  /* a button pressed: KOS_GFX_MOUSE_BUTTON(ev) */
#define KOS_GFX_EVENT_MOUSE_UP    8u  /* a button released */
#define KOS_GFX_EVENT_MOUSE_MOVE  9u  /* the pointer moved */
/* ABI 3: the wheel turned while the pointer was over the client area (windows
   opened with abi_version >= 3 only). KOS_GFX_WHEEL(ev) notches, > 0 when it
   turned away from the user (scroll up), < 0 towards the user (scroll down). */
#define KOS_GFX_EVENT_MOUSE_WHEEL 10u
/* ABI 4: the client area's size, KOS_GFX_RESIZE_W(ev) x KOS_GFX_RESIZE_H(ev).
   A KOS_GFX_WINDOW_MAXIMIZED window gets it first, before anything else. */
#define KOS_GFX_EVENT_RESIZE      11u
#define KOS_GFX_RESIZE_W(ev)      ((ev).key)
#define KOS_GFX_RESIZE_H(ev)      ((ev).text)

#define KOS_GFX_BUTTON_LEFT       0x01u
#define KOS_GFX_BUTTON_RIGHT      0x02u
#define KOS_GFX_BUTTON_MIDDLE     0x04u

#define KOS_GFX_MOUSE_X(ev)       ((int32_t)(ev).key)
#define KOS_GFX_MOUSE_Y(ev)       ((int32_t)(ev).text)
#define KOS_GFX_MOUSE_BUTTON(ev)  ((ev).flags)   /* DOWN/UP: the button that changed */
#define KOS_GFX_MOUSE_BUTTONS(ev) ((ev).count)   /* buttons held after the event */
#define KOS_GFX_WHEEL(ev)         ((int32_t)(ev).flags)  /* MOUSE_WHEEL: notches */

/* Event flags */
#define KOS_GFX_EVF_REPEAT        0x01u  /* KEY_DOWN generated by auto-repeat */

/* Modifier bits, as they were when the event happened */
#define KOS_GFX_MOD_SHIFT         0x01u
#define KOS_GFX_MOD_CTRL          0x02u
#define KOS_GFX_MOD_ALT           0x04u

/* Key codes (kos_gfx_event_t.key). Keys that produce a character use the
   ASCII code of their unshifted character on a US keyboard ('a', '1', ' ',
   ...), which names the key by its position; `text` carries the character
   the desktop's layout (US or ES) and modifiers produce ('A', '!'), or 0.
   The numeric keypad's 0-9 and '.' give their digit ('7', text '7') while
   Num Lock is on and the navigation key printed on them (KOS_GFX_KEY_HOME)
   while it is off; Shift held swaps the two. Its / * - + are '/' '*' '-'
   '+' and its Enter is KOS_GFX_KEY_ENTER, always. */
#define KOS_GFX_KEY_UNKNOWN       0x000u
#define KOS_GFX_KEY_BACKSPACE     0x008u
#define KOS_GFX_KEY_TAB           0x009u
#define KOS_GFX_KEY_ENTER         0x00Du
#define KOS_GFX_KEY_ESCAPE        0x01Bu
#define KOS_GFX_KEY_SPACE         0x020u
#define KOS_GFX_KEY_UP            0x100u
#define KOS_GFX_KEY_DOWN          0x101u
#define KOS_GFX_KEY_LEFT          0x102u
#define KOS_GFX_KEY_RIGHT         0x103u
#define KOS_GFX_KEY_HOME          0x104u
#define KOS_GFX_KEY_END           0x105u
#define KOS_GFX_KEY_PAGEUP        0x106u
#define KOS_GFX_KEY_PAGEDOWN      0x107u
#define KOS_GFX_KEY_INSERT        0x108u
#define KOS_GFX_KEY_DELETE        0x109u
#define KOS_GFX_KEY_SHIFT         0x110u
#define KOS_GFX_KEY_CTRL          0x111u
#define KOS_GFX_KEY_ALT           0x112u
#define KOS_GFX_KEY_F1            0x120u  /* F1..F12 are consecutive */
#define KOS_GFX_KEY_F12           0x12Bu

typedef struct kos_gfx_event {
    uint32_t         type;      /* KOS_GFX_EVENT_* */
    kos_gfx_window_t window;    /* window the event belongs to */
    uint32_t         key;       /* KEY_DOWN/KEY_UP: KOS_GFX_KEY_* or ASCII; MOUSE_*: x */
    uint32_t         text;      /* KEY_DOWN: character produced, 0 if none; MOUSE_*: y */
    uint32_t         modifiers; /* KOS_GFX_MOD_* */
    uint32_t         flags;     /* KOS_GFX_EVF_*; MOUSE_DOWN/UP: the button; MOUSE_WHEEL: notches */
    uint32_t         count;     /* OVERFLOW: events dropped; MOUSE_*: buttons held; 0 otherwise */
    uint32_t         time_ms;   /* uptime in milliseconds when it happened */
} kos_gfx_event_t;

/* ---- Functions ---------------------------------------------------------- */

/* Open a window with a client area of desc->width x desc->height. On success
   writes the handle to *out and returns KOS_GFX_OK; the window starts black
   until the first present. Text mode returns KOS_GFX_E_UNAVAILABLE. Windows
   still open when the process ends are closed for it. */
int32_t kos_gfx_open(const kos_gfx_window_desc_t* desc, kos_gfx_window_t* out);

/* Copy one frame into the window. The surface must match the window's format
   and size; stride and length are checked before anything is read, so a bad
   surface returns KOS_GFX_E_INVALID and leaves the window unchanged. The
   desktop scales the window as it does for its own windows. */
int32_t kos_gfx_present(kos_gfx_window_t window, const kos_gfx_surface_t* surface);

/* Take the oldest pending event of `window`, or of any window of the process
   when window is KOS_GFX_NO_WINDOW. Returns 1 and fills *out when there is
   one, 0 when none arrived within timeout_ms (0 = return at once, never
   blocks), or a negative error. Waiting never blocks the desktop. */
int32_t kos_gfx_next_event(kos_gfx_window_t window, kos_gfx_event_t* out, uint32_t timeout_ms);

/* Close the window and free its surface and queued events. The handle is
   invalid afterwards. */
int32_t kos_gfx_close(kos_gfx_window_t window);

/* ---- Layout checks (i386 ELF32) ----------------------------------------- */

#if defined(__i386__) && !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define KOS_GFX__CHECK(c, m) _Static_assert(c, m)
#elif defined(__i386__) && defined(__cplusplus) && __cplusplus >= 201103L
#define KOS_GFX__CHECK(c, m) static_assert(c, m)
#endif

#ifdef KOS_GFX__CHECK
KOS_GFX__CHECK(sizeof(kos_gfx_window_t) == 4, "kos_gfx_window_t must be 4 bytes");
KOS_GFX__CHECK(sizeof(kos_gfx_window_desc_t) == 72, "kos_gfx_window_desc_t layout changed");
KOS_GFX__CHECK(sizeof(kos_gfx_surface_t) == 28, "kos_gfx_surface_t layout changed");
KOS_GFX__CHECK(sizeof(kos_gfx_event_t) == 32, "kos_gfx_event_t layout changed");
#undef KOS_GFX__CHECK
#endif

/* ---- Layout checks (x86-64 ELF64, #389) ----------------------------------
   The same fields; only the surface grows, its pixels pointer being 8 bytes
   at offset 24 (kos/user_syscall64.h: KOS64_SC_GFX_SURFACE_SIZE). */

#if defined(__x86_64__) && !defined(__cplusplus) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define KOS_GFX__CHECK64(c, m) _Static_assert(c, m)
#elif defined(__x86_64__) && defined(__cplusplus) && __cplusplus >= 201103L
#define KOS_GFX__CHECK64(c, m) static_assert(c, m)
#endif

#ifdef KOS_GFX__CHECK64
KOS_GFX__CHECK64(sizeof(kos_gfx_window_t) == 4, "kos_gfx_window_t must be 4 bytes");
KOS_GFX__CHECK64(sizeof(kos_gfx_window_desc_t) == 72, "kos_gfx_window_desc_t layout changed");
KOS_GFX__CHECK64(sizeof(kos_gfx_surface_t) == 32, "kos_gfx_surface_t (x86-64) layout changed");
KOS_GFX__CHECK64(__builtin_offsetof(kos_gfx_surface_t, pixels) == 24, "kos_gfx_surface_t (x86-64) pixels offset");
KOS_GFX__CHECK64(sizeof(kos_gfx_event_t) == 32, "kos_gfx_event_t layout changed");
#undef KOS_GFX__CHECK64
#endif

#ifdef __cplusplus
}
#endif

#endif /* KOS_GFX_H */
