// gfxtest: checks the window part of the graphics API (<kos/gfx.h>).
//
//   gfxtest            run the checks, keep window B open and exit (the
//                      desktop must close it for the program)
//   gfxtest hold       the same, but wait 5 s before exiting (to look at it)
//   gfxtest child H    used by gfxtest itself: try to use handle H, which
//                      belongs to another process
//   gfxtest pattern    show a 320x200 test pattern (padded rows) for 6 s,
//                      after scribbling over the buffer without presenting:
//                      the window must keep showing the pattern
//
//   gfxtest keys       open windows "keys A" and "keys B" and log every event
//                      (also to /home/gfxkeys.log) until both are closed with
//                      their close buttons. Pressing 's' in a window stops
//                      reading events for 5 s, to fill the queue.
//
// The pattern: eight vertical bars in the top half (white, yellow, cyan,
// green, magenta, red, blue, black) and a red ramp in the bottom half, from
// black on row 100 to full red on row 199. The row padding is filled with
// green 0x00FF00, which must never appear.
//
// Prints one PASS/FAIL line per check and a summary. In text mode the only
// check is that opening a window returns KOS_GFX_E_UNAVAILABLE.

#ifdef KOS_RING3_GRAPHICS_DEMO
#include "../user/gfx_demo_runtime.h"
#else
#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/proc.h>
#include <lib/libc/net.h>
#endif
#include <kos/gfx.h>

static int g_fail = 0, g_pass = 0;

static void check(const char* what, int32_t got, int32_t want) {
    if (got == want) { ++g_pass; kos_printf("PASS %s\n", what); }
    else { ++g_fail; kos_printf("FAIL %s: got %d, want %d\n", what, got, want); }
}

static kos_gfx_window_desc_t desc(uint32_t w, uint32_t h, const char* title) {
    kos_gfx_window_desc_t d;
    memset(&d, 0, sizeof d);
    d.struct_size = sizeof d;
    d.abi_version = KOS_GFX_ABI_VERSION;
    d.width = w;
    d.height = h;
    d.format = KOS_GFX_FORMAT_XRGB8888;
    uint32_t i = 0;
    for (; title[i] && i + 1 < sizeof d.title; ++i) d.title[i] = title[i];
    return d;
}

#ifndef KOS_RING3_GRAPHICS_DEMO
static uint32_t parse_hex(const char* s) {
    uint32_t v = 0;
    for (; s && *s; ++s) {
        char c = *s;
        if (c >= '0' && c <= '9') v = v * 16 + (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v = v * 16 + (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v = v * 16 + (uint32_t)(c - 'A' + 10);
        else break;
    }
    return v;
}

#endif

#define PW 320
#define PH 200
#define PAD 16                       /* pixels of padding per row */
static uint32_t g_buf[(PW + PAD) * PH];

static const uint32_t kBars[8] = {
    0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFF0000, 0x0000FF, 0x000000
};

// Draw the pattern with `pitch` pixels per row (PW or PW + PAD).
static void draw_pattern(uint32_t pitch) {
    for (uint32_t y = 0; y < PH; ++y) {
        uint32_t* row = g_buf + y * pitch;
        for (uint32_t x = 0; x < PW; ++x)
            row[x] = y < PH / 2 ? kBars[x / (PW / 8)] : KOS_GFX_RGB((y - PH / 2) * 255 / (PH / 2 - 1), 0, 0);
        for (uint32_t x = PW; x < pitch; ++x) row[x] = 0x00FF00;
    }
}

static kos_gfx_surface_t surface(uint32_t pitch) {
    kos_gfx_surface_t sf;
    sf.struct_size = sizeof sf;
    sf.format = KOS_GFX_FORMAT_XRGB8888;
    sf.width = PW;
    sf.height = PH;
    sf.stride = pitch * 4;
    sf.length = pitch * 4 * PH;
    sf.pixels = g_buf;
    return sf;
}

static int pattern(void) {
    kos_gfx_window_desc_t d = desc(PW, PH, "gfxtest pattern");
    kos_gfx_window_t w = 0;
    check("open pattern window", kos_gfx_open(&d, &w), KOS_GFX_OK);
    if (!w) return 1;
#ifdef KOS_RING3_GRAPHICS_DEMO
    draw_pattern(PW);
    kos_gfx_surface_t sf = surface(PW);
#else
    draw_pattern(PW + PAD);
    kos_gfx_surface_t sf = surface(PW + PAD);
#endif
    check("present test pattern", kos_gfx_present(w, &sf), KOS_GFX_OK);
    // Changing the buffer after present must not touch the delivered frame
    for (uint32_t i = 0; i < sizeof g_buf / 4; ++i) g_buf[i] = 0x00FF00;
    kos_sleep_ms(6000);
    kos_gfx_close(w);
    return g_fail ? 1 : 0;
}

static void present_checks(kos_gfx_window_t w) {
    kos_gfx_surface_t sf;
    draw_pattern(PW);
    sf = surface(PW);
    check("present 320x200, packed rows", kos_gfx_present(w, &sf), KOS_GFX_OK);
#ifdef KOS_RING3_GRAPHICS_DEMO
    sf = surface(PW + PAD);
    check("padded rows refused in Ring 3", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
#else
    draw_pattern(PW + PAD);
    sf = surface(PW + PAD);
    check("present 320x200, padded rows", kos_gfx_present(w, &sf), KOS_GFX_OK);
    sf.length = sf.stride * (PH - 1) + PW * 4;
    check("length = exact minimum (last row unpadded)", kos_gfx_present(w, &sf), KOS_GFX_OK);
#endif
    sf = surface(PW); sf.length -= 1;
    check("length one byte short refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);

    sf = surface(PW); sf.stride = PW * 4 - 4;
    check("stride below width*4 refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    sf = surface(PW); sf.stride = PW * 4 + 2;
    check("stride not a multiple of 4 refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
#ifndef KOS_RING3_GRAPHICS_DEMO
    sf = surface(PW); sf.stride = 0x40000000u; sf.length = 0xFFFFFFFFu;
    check("stride*height overflowing 32 bits refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    sf = surface(PW); sf.pixels = (const void*)0xFFFFF000u; sf.length = 0xFFFFFFFFu;
    check("buffer wrapping past 4 GiB refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    sf = surface(PW); sf.pixels = (const void*)0x01F00000u;
    check("unmapped buffer refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    sf = surface(PW); sf.pixels = (const uint8_t*)g_buf + 2;
    check("misaligned buffer refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
#endif
    sf = surface(PW); sf.pixels = 0;
    check("null pixels refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    sf = surface(PW); sf.width = PW - 1;
    check("size different from the window refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    sf = surface(PW); sf.format = 2;
    check("unknown format refused", kos_gfx_present(w, &sf), KOS_GFX_E_UNSUPPORTED);
    sf = surface(PW); sf.struct_size = 8;
    check("short struct_size refused", kos_gfx_present(w, &sf), KOS_GFX_E_INVALID);
    check("null surface refused", kos_gfx_present(w, 0), KOS_GFX_E_INVALID);
}

static const char* ev_name(uint32_t t) {
    switch (t) {
        case KOS_GFX_EVENT_KEY_DOWN: return "KEY_DOWN";
        case KOS_GFX_EVENT_KEY_UP: return "KEY_UP";
        case KOS_GFX_EVENT_FOCUS_IN: return "FOCUS_IN";
        case KOS_GFX_EVENT_FOCUS_OUT: return "FOCUS_OUT";
        case KOS_GFX_EVENT_CLOSE: return "CLOSE";
        case KOS_GFX_EVENT_OVERFLOW: return "OVERFLOW";
        default: return "?";
    }
}

static void fill(kos_gfx_window_t w, uint32_t color) {
    for (uint32_t i = 0; i < 160 * 80; ++i) g_buf[i] = color;
    kos_gfx_surface_t sf = { sizeof sf, KOS_GFX_FORMAT_XRGB8888, 160, 80, 160 * 4, 160 * 80 * 4, g_buf };
    kos_gfx_present(w, &sf);
}

static int keys(void) {
    kos_gfx_window_t win[2] = { 0, 0 };
    const char* names[2] = { "keys A", "keys B" };
    for (int k = 0; k < 2; ++k) {
        kos_gfx_window_desc_t d = desc(160, 80, names[k]);
        if (kos_gfx_open(&d, &win[k]) != KOS_GFX_OK) { kos_printf("open failed\n"); return 1; }
        fill(win[k], 0x404040);
    }
#ifndef KOS_RING3_GRAPHICS_DEMO
    kos_writefile((const int8_t*)"/home/gfxkeys.log", (const uint8_t*)"", 0, 0);
#endif
    uint32_t n = 0;
    while (win[0] || win[1]) {
        kos_gfx_event_t ev;
        const int32_t r = kos_gfx_next_event(KOS_GFX_NO_WINDOW, &ev, 100);
        if (r < 0) { kos_printf("next_event error %d\n", r); break; }
        if (r == 0) continue;
        const int k = ev.window == win[0] ? 0 : (ev.window == win[1] ? 1 : -1);
        char line[96];
        snprintf(line, sizeof line, "%u %c %s key=%x text=%x mods=%x%s%s count=%u\n", ++n,
                 k == 0 ? 'A' : (k == 1 ? 'B' : '?'), ev_name(ev.type), ev.key, ev.text, ev.modifiers,
                 (ev.flags & KOS_GFX_EVF_REPEAT) ? " REPEAT" : "", "", ev.count);
        kos_puts((const int8_t*)line);
#ifndef KOS_RING3_GRAPHICS_DEMO
        kos_writefile((const int8_t*)"/home/gfxkeys.log", (const uint8_t*)line, strlen(line), 1);
#endif
        if (k < 0) continue;
        if (ev.type == KOS_GFX_EVENT_FOCUS_IN) fill(win[k], 0x00A000);
        if (ev.type == KOS_GFX_EVENT_FOCUS_OUT) fill(win[k], 0x404040);
        if (ev.type == KOS_GFX_EVENT_KEY_DOWN && ev.key == 's' && !(ev.flags & KOS_GFX_EVF_REPEAT)) {
            kos_puts((const int8_t*)"stalling 5 s\n");
            kos_sleep_ms(5000);
        }
        if (ev.type == KOS_GFX_EVENT_CLOSE) { kos_gfx_close(win[k]); win[k] = 0; }
    }
    kos_puts((const int8_t*)"keys: both windows closed\n");
    return 0;
}

static void event_checks(kos_gfx_window_t w) {
    kos_gfx_event_t ev;
#ifdef KOS_RING3_GRAPHICS_DEMO
    // Open is queued: the compositor may still deliver focus events after
    // the initial drain. Wait for one quiet interval, not a particular order.
    int32_t r = 1;
    uint32_t dt = 0;
    for (unsigned i = 0; i < 8 && r > 0; ++i) {
        const uint32_t t0 = kos_uptime_ms();
        r = kos_gfx_next_event(w, &ev, 200);
        dt = kos_uptime_ms() - t0;
    }
    check("idle wait returns 0", r, 0);
    check("idle wait did not return early", dt >= 200, 1);
    check("nonblocking poll is empty", kos_gfx_next_event(w, &ev, 0), 0);
#else
    // Drain what is queued (FOCUS_IN and FOCUS_OUT from opening the windows)
    while (kos_gfx_next_event(w, &ev, 0) > 0) { }
    uint32_t t0 = kos_uptime_ms();
    int32_t r = kos_gfx_next_event(w, &ev, 0);
    uint32_t dt = kos_uptime_ms() - t0;
    check("timeout 0 returns at once with no event", r, 0);
    check("timeout 0 took under 20 ms", dt < 20, 1);
    t0 = kos_uptime_ms();
    r = kos_gfx_next_event(w, &ev, 200);
    dt = kos_uptime_ms() - t0;
    check("timeout 200 ms returns 0 with no event", r, 0);
    check("timeout 200 ms waited 200..400 ms", dt >= 200 && dt < 400, 1);
    if (!(dt >= 200 && dt < 400)) kos_printf("     waited %u ms\n", dt);
#endif
    check("null event pointer refused", kos_gfx_next_event(w, 0, 0), KOS_GFX_E_INVALID);
    while (kos_gfx_next_event(KOS_GFX_NO_WINDOW, &ev, 0) > 0) { }   // the other window's focus events
    check("any-window wait returns 0 with no event", kos_gfx_next_event(KOS_GFX_NO_WINDOW, &ev, 0), 0);
}

#ifndef KOS_RING3_GRAPHICS_DEMO
static int child(const char* hex) {
    kos_gfx_window_t h = parse_hex(hex);
    kos_gfx_event_t ev;
    check("child: close of another process's window refused", kos_gfx_close(h), KOS_GFX_E_HANDLE);
    check("child: events of another process's window refused", kos_gfx_next_event(h, &ev, 0), KOS_GFX_E_HANDLE);
    draw_pattern(PW);
    kos_gfx_surface_t sf = surface(PW);
    check("child: present to another process's window refused", kos_gfx_present(h, &sf), KOS_GFX_E_HANDLE);
    return g_fail ? 1 : 0;
}

#endif

int main(void) {
    const int32_t argc = kos_argc();
    const char* a1 = argc > 1 ? (const char*)kos_argv(1) : "";
#ifndef KOS_RING3_GRAPHICS_DEMO
    if (strcmp(a1, "child") == 0) return child(argc > 2 ? (const char*)kos_argv(2) : "0");
#endif
    if (strcmp(a1, "pattern") == 0) return pattern();
    if (strcmp(a1, "keys") == 0) return keys();

    kos_gfx_window_desc_t d = desc(320, 200, "gfxtest A");
    kos_gfx_window_t a = 0, b = 0;
    int32_t r = kos_gfx_open(&d, &a);
    if (r == KOS_GFX_E_UNAVAILABLE) {
        kos_printf("PASS no graphical desktop: open returns KOS_GFX_E_UNAVAILABLE\n");
        return 0;
    }
    check("open window A (320x200)", r, KOS_GFX_OK);
    d = desc(200, 120, "gfxtest B");
    check("open window B (200x120)", kos_gfx_open(&d, &b), KOS_GFX_OK);
    check("handles differ and are not 0", a && b && a != b, 1);
    kos_printf("     A = %x, B = %x\n", a, b);

    present_checks(a);
    event_checks(a);

    // Bad descriptions
    kos_gfx_window_t x = 0;
    d = desc(0, 100, "bad");
    check("width 0 refused", kos_gfx_open(&d, &x), KOS_GFX_E_INVALID);
    d = desc(KOS_GFX_MAX_WIDTH + 1, 100, "bad");
    check("width over the maximum refused", kos_gfx_open(&d, &x), KOS_GFX_E_INVALID);
    d = desc(100, 100, "bad"); d.format = 2;
    check("unknown format refused", kos_gfx_open(&d, &x), KOS_GFX_E_UNSUPPORTED);
    d = desc(100, 100, "bad"); d.abi_version = KOS_GFX_ABI_VERSION + 1;
    check("newer ABI version refused", kos_gfx_open(&d, &x), KOS_GFX_E_UNSUPPORTED);
    d = desc(100, 100, "bad"); d.struct_size = 8;
    check("short struct_size refused", kos_gfx_open(&d, &x), KOS_GFX_E_INVALID);
    check("null desc refused", kos_gfx_open(0, &x), KOS_GFX_E_INVALID);

    // Cross-process ownership on the isolated ABI is covered by ring3-media-test.
#ifndef KOS_RING3_GRAPHICS_DEMO
    // Another process may not use our handles
    {
        char cmd[48];
        snprintf(cmd, sizeof cmd, "gfxtest child %x", a);
        int32_t code = -1;
        int32_t rr = kos_run((const int8_t*)cmd, 0, 0, &code);
        check("child process ran", rr, 0);
        check("child process saw its access refused", code, 0);
    }

#endif

    // Close A: the handle dies, even for this process
    check("close A", kos_gfx_close(a), KOS_GFX_OK);
    check("close A again (stale handle) refused", kos_gfx_close(a), KOS_GFX_E_HANDLE);
    kos_gfx_event_t ev;
    check("stale handle refused by next_event", kos_gfx_next_event(a, &ev, 0), KOS_GFX_E_HANDLE);
    {
        kos_gfx_surface_t sf = surface(PW);
        check("stale handle refused by present", kos_gfx_present(a, &sf), KOS_GFX_E_HANDLE);
    }
    check("made-up handle refused", kos_gfx_close(0x12345678u), KOS_GFX_E_HANDLE);
    check("handle 0 refused", kos_gfx_close(KOS_GFX_NO_WINDOW), KOS_GFX_E_HANDLE);
    while (kos_gfx_next_event(b, &ev, 0) > 0) { }      // its focus events
    check("B still valid", kos_gfx_next_event(b, &ev, 0), 0);

    // Keep B open; attempts beyond the per-process limit must be refused.
    kos_gfx_window_t more[KOS_GFX_MAX_WINDOWS];
    uint32_t opened = 0;
    int32_t last = KOS_GFX_OK;
    for (uint32_t i = 0; i < KOS_GFX_MAX_WINDOWS; ++i) {
        d = desc(80, 60, "gfxtest extra");
        last = kos_gfx_open(&d, &more[i]);
        if (last != KOS_GFX_OK) break;
        ++opened;
    }
    check("windows beyond the per-process limit refused", last, KOS_GFX_E_LIMIT);
    kos_printf("     opened %u extra windows before the limit\n", opened);
    for (uint32_t i = 0; i < opened; ++i) kos_gfx_close(more[i]);

    if (strcmp(a1, "hold") == 0) kos_sleep_ms(5000);

    kos_printf("gfxtest: %d passed, %d failed. Window B is left open on purpose.\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
