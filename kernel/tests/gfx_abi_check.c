/* Compile-time check of the <kos/gfx.h> ABI on i386 (ELF32).
 *
 * Built as part of the normal build (target gfx_abi_check) with the same
 * -m32 flags as the applications and -Werror. It includes nothing but the
 * public header, so it also proves that a C program compiles against the
 * API without any compositor type. Nothing here is linked or run.
 *
 * If one of these fails, an existing field was moved or resized: that breaks
 * every program already built. Append new fields at the end instead and bump
 * KOS_GFX_ABI_VERSION (see kernel/docs/gfx_api.md). */

#include <kos/gfx.h>

#define CHECK(c) _Static_assert(c, #c)
#define OFF(t, f) __builtin_offsetof(t, f)

CHECK(sizeof(void*) == 4);
CHECK(KOS_GFX_ABI_VERSION == 4u);
/* ABI 4: maximized windows, told their size by the first event */
CHECK(KOS_GFX_WINDOW_MAXIMIZED == 1u && KOS_GFX_EVENT_RESIZE == 11u);
/* ABI 2: mouse events, carried in the existing event fields */
CHECK(KOS_GFX_EVENT_MOUSE_DOWN == 7u && KOS_GFX_EVENT_MOUSE_UP == 8u && KOS_GFX_EVENT_MOUSE_MOVE == 9u);
CHECK(KOS_GFX_EVENT_MOUSE_WHEEL == 10u);
CHECK(KOS_GFX_BUTTON_LEFT == 1u && KOS_GFX_BUTTON_RIGHT == 2u && KOS_GFX_BUTTON_MIDDLE == 4u);

CHECK(sizeof(kos_gfx_window_t) == 4);

CHECK(sizeof(kos_gfx_window_desc_t) == 72);
CHECK(OFF(kos_gfx_window_desc_t, struct_size) == 0);
CHECK(OFF(kos_gfx_window_desc_t, abi_version) == 4);
CHECK(OFF(kos_gfx_window_desc_t, width) == 8);
CHECK(OFF(kos_gfx_window_desc_t, height) == 12);
CHECK(OFF(kos_gfx_window_desc_t, format) == 16);
CHECK(OFF(kos_gfx_window_desc_t, flags) == 20);
CHECK(OFF(kos_gfx_window_desc_t, title) == 24);

CHECK(sizeof(kos_gfx_surface_t) == 28);
CHECK(OFF(kos_gfx_surface_t, struct_size) == 0);
CHECK(OFF(kos_gfx_surface_t, format) == 4);
CHECK(OFF(kos_gfx_surface_t, width) == 8);
CHECK(OFF(kos_gfx_surface_t, height) == 12);
CHECK(OFF(kos_gfx_surface_t, stride) == 16);
CHECK(OFF(kos_gfx_surface_t, length) == 20);
CHECK(OFF(kos_gfx_surface_t, pixels) == 24);

CHECK(sizeof(kos_gfx_event_t) == 32);
CHECK(OFF(kos_gfx_event_t, type) == 0);
CHECK(OFF(kos_gfx_event_t, window) == 4);
CHECK(OFF(kos_gfx_event_t, key) == 8);
CHECK(OFF(kos_gfx_event_t, text) == 12);
CHECK(OFF(kos_gfx_event_t, modifiers) == 16);
CHECK(OFF(kos_gfx_event_t, flags) == 20);
CHECK(OFF(kos_gfx_event_t, count) == 24);
CHECK(OFF(kos_gfx_event_t, time_ms) == 28);

/* Constants are part of the ABI too: values never change. */
CHECK(KOS_GFX_OK == 0 && KOS_GFX_E_INVALID == -1 && KOS_GFX_E_UNAVAILABLE == -2 &&
      KOS_GFX_E_NO_MEMORY == -3 && KOS_GFX_E_LIMIT == -4 && KOS_GFX_E_HANDLE == -5 &&
      KOS_GFX_E_UNSUPPORTED == -6 && KOS_GFX_E_DEVICE_LOST == -7);
CHECK(KOS_GFX_FORMAT_XRGB8888 == 1u);
CHECK(KOS_GFX_EVENT_KEY_DOWN == 1u && KOS_GFX_EVENT_KEY_UP == 2u &&
      KOS_GFX_EVENT_FOCUS_IN == 3u && KOS_GFX_EVENT_FOCUS_OUT == 4u &&
      KOS_GFX_EVENT_CLOSE == 5u && KOS_GFX_EVENT_OVERFLOW == 6u);
CHECK(KOS_GFX_KEY_F12 - KOS_GFX_KEY_F1 == 11);
CHECK(KOS_GFX_RGB(0x12, 0x34, 0x56) == 0x00123456u);

/* A typical caller, to make sure the prototypes are usable from C. */
int32_t kos_gfx_abi_check_usage(void);
int32_t kos_gfx_abi_check_usage(void) {
    static uint32_t pixels[4 * 2];
    kos_gfx_window_desc_t d = { sizeof d, KOS_GFX_ABI_VERSION, 4, 2,
                                KOS_GFX_FORMAT_XRGB8888, 0, "check" };
    kos_gfx_window_t w = KOS_GFX_NO_WINDOW;
    int32_t r = kos_gfx_open(&d, &w);
    if (r != KOS_GFX_OK) return r;
    kos_gfx_surface_t s = { sizeof s, KOS_GFX_FORMAT_XRGB8888, 4, 2, 4 * 4, sizeof pixels, pixels };
    r = kos_gfx_present(w, &s);
    kos_gfx_event_t ev;
    while (kos_gfx_next_event(w, &ev, 0) > 0) {
        if (ev.type == KOS_GFX_EVENT_CLOSE) break;
    }
    kos_gfx_close(w);
    return r;
}
