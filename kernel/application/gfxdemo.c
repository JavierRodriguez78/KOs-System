// gfxdemo: a small program for the graphics API (<kos/gfx.h>).
//
//   gfxdemo        one 320x200 window
//   gfxdemo 2      two windows, to try focus changes
//
// Hold an arrow key to move the orange square of the focused window (120
// pixels per second). The frame is green while the window has the keyboard
// and grey when it does not; the four bars at the edges light up while their
// arrow is held. Losing the focus stops the square (the desktop releases the
// held keys first). Esc or the close button closes a window; the program
// ends when its last window is closed and prints what it saw.
//
// Needs the graphical desktop; in text mode it says so and exits with 1.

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
#include <kos/context_menu.h>

extern const uint8_t g_font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");

#define W 320
#define H 200
#define SQ 24              /* square side */
#define BORDER 3
#define SPEED 120          /* pixels per second */
#define FRAME_MS 16

#define UP 0
#define DOWN 1
#define LEFT 2
#define RIGHT 3

typedef struct {
    kos_gfx_window_t win;
    int focused;
    int held[4];
    int32_t x1000, y1000;  /* square position, in 1/1000 pixel */
    uint32_t color;
    int dirty;
    kos_context_menu_t menu;
    int menu_left;
} View;

static uint32_t g_frame[W * H];

static struct {
    uint32_t frames, key_downs, repeats, key_ups, focus_in, focus_out, closes, overflows;
} g_stats;

static void rect(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t c) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    for (int32_t j = 0; j < h; ++j) {
        uint32_t* row = g_frame + (y + j) * W + x;
        for (int32_t i = 0; i < w; ++i) row[i] = c;
    }
}

static void draw_menu(const kos_context_menu_t* m) {
    static const char* labels[] = {"Center square", "Change color", "Close window"};
    rect(m->x, m->y, m->width, m->rows * m->row_height, 0x121B2B);
    for (int i = 0; i < m->rows; ++i) {
        const int y = m->y + i * m->row_height;
        rect(m->x + 1, y + 1, m->width - 2, m->row_height - 2,
             i == m->hover ? 0x475F89 : 0x293950);
        for (int j = 0; labels[i][j]; ++j) {
            const uint8_t* glyph = g_font[(unsigned)labels[i][j] - 32u];
            for (int r = 0; r < 8; ++r)
                for (int c = 0; c < 8; ++c)
                    if (glyph[r] & (1u << c))
                        rect(m->x + 8 + j * 8 + c, y + 5 + r, 1, 1, 0xF5F7FB);
        }
    }
}

static void draw(View* v) {
    const uint32_t bg = 0x101828, grid = 0x1C2840;
    const uint32_t frame = v->focused ? 0x20C040 : 0x606060;
    const uint32_t on = 0xFFD040, off = 0x303848;
    rect(0, 0, W, H, bg);
    for (int32_t x = 20; x < W; x += 20) rect(x, 0, 1, H, grid);
    for (int32_t y = 20; y < H; y += 20) rect(0, y, W, 1, grid);
    rect(0, 0, W, BORDER, frame);
    rect(0, H - BORDER, W, BORDER, frame);
    rect(0, 0, BORDER, H, frame);
    rect(W - BORDER, 0, BORDER, H, frame);
    // Arrow indicators, centred on each edge
    rect(W / 2 - 20, BORDER + 2, 40, 4, v->held[UP] ? on : off);
    rect(W / 2 - 20, H - BORDER - 6, 40, 4, v->held[DOWN] ? on : off);
    rect(BORDER + 2, H / 2 - 20, 4, 40, v->held[LEFT] ? on : off);
    rect(W - BORDER - 6, H / 2 - 20, 4, 40, v->held[RIGHT] ? on : off);
    rect(v->x1000 / 1000, v->y1000 / 1000, SQ, SQ, v->color);
    if (v->menu.open) draw_menu(&v->menu);
    kos_gfx_surface_t s = { sizeof s, KOS_GFX_FORMAT_XRGB8888, W, H, W * 4, sizeof g_frame, g_frame };
    if (kos_gfx_present(v->win, &s) == KOS_GFX_OK) ++g_stats.frames;
    v->dirty = 0;
}

static int arrow(uint32_t key) {
    switch (key) {
        case KOS_GFX_KEY_UP: return UP;
        case KOS_GFX_KEY_DOWN: return DOWN;
        case KOS_GFX_KEY_LEFT: return LEFT;
        case KOS_GFX_KEY_RIGHT: return RIGHT;
        default: return -1;
    }
}

static void close_view(View* v) {
    if (!v->win) return;
    kos_gfx_close(v->win);
    v->win = 0;
}

static void menu_action(View* v, int row) {
    if (row == 0) {
        v->x1000 = (W - SQ) / 2 * 1000;
        v->y1000 = (H - SQ) / 2 * 1000;
    } else if (row == 1) {
        v->color = v->color == 0xE668C9u ? 0xFF8020u : 0xE668C9u;
    } else if (row == 2) {
        close_view(v);
    }
    v->dirty = 1;
}

static int menu_input(View* v, const kos_gfx_event_t* ev) {
    kos_context_menu_t* m = &v->menu;
    if (ev->type == KOS_GFX_EVENT_MOUSE_DOWN ||
        ev->type == KOS_GFX_EVENT_MOUSE_UP || ev->type == KOS_GFX_EVENT_MOUSE_MOVE) {
        const int x = KOS_GFX_MOUSE_X(*ev), y = KOS_GFX_MOUSE_Y(*ev);
        if (ev->type == KOS_GFX_EVENT_MOUSE_DOWN && KOS_GFX_MOUSE_BUTTON(*ev) == KOS_GFX_BUTTON_RIGHT) {
            if (x >= 0 && x < W && y >= 0 && y < H &&
                !(KOS_GFX_MOUSE_BUTTONS(*ev) & KOS_GFX_BUTTON_LEFT)) {
                (void)kos_menu_open(m, x, y, 132, 18, 3, W, H);
                v->dirty = 1;
            }
            return 1;
        }
        if (ev->type == KOS_GFX_EVENT_MOUSE_UP && KOS_GFX_MOUSE_BUTTON(*ev) == KOS_GFX_BUTTON_LEFT) {
            if (m->open && v->menu_left) menu_action(v, kos_menu_release(m, x, y));
            v->menu_left = 0;
            return 1;
        }
        if (!m->open) return 0;
        const int row = kos_menu_item_at(m, x, y);
        if (ev->type == KOS_GFX_EVENT_MOUSE_MOVE) {
            if (m->hover != row) { m->hover = row; v->dirty = 1; }
        } else if (ev->type == KOS_GFX_EVENT_MOUSE_DOWN && KOS_GFX_MOUSE_BUTTON(*ev) == KOS_GFX_BUTTON_LEFT) {
            v->menu_left = 1;
            if (row < 0) kos_menu_close(m);
            else m->pressed = m->hover = row;
            v->dirty = 1;
        }
        return 1;
    }
    if (!m->open || ev->type != KOS_GFX_EVENT_KEY_DOWN) return 0;
    if (ev->key == KOS_GFX_KEY_ESCAPE) kos_menu_close(m);
    else if (ev->key == KOS_GFX_KEY_ENTER) {
        const int row = m->hover;
        kos_menu_close(m);
        menu_action(v, row);
    } else if (ev->key == KOS_GFX_KEY_UP || ev->key == KOS_GFX_KEY_DOWN) {
        const int delta = ev->key == KOS_GFX_KEY_UP ? -1 : 1;
        m->hover = m->hover < 0 ? (delta < 0 ? m->rows - 1 : 0) :
                   (m->hover + m->rows + delta) % m->rows;
    }
    v->dirty = 1;
    return 1;
}

static void on_event(View* views, int n, const kos_gfx_event_t* ev) {
    View* v = 0;
    for (int i = 0; i < n; ++i) if (views[i].win && views[i].win == ev->window) v = &views[i];
    if (!v || menu_input(v, ev)) return;
    switch (ev->type) {
        case KOS_GFX_EVENT_KEY_DOWN: {
            if (ev->flags & KOS_GFX_EVF_REPEAT) { ++g_stats.repeats; break; }
            ++g_stats.key_downs;
            if (ev->key == KOS_GFX_KEY_ESCAPE) { close_view(v); break; }
            const int a = arrow(ev->key);
            if (a >= 0) { v->held[a] = 1; v->dirty = 1; }
            break;
        }
        case KOS_GFX_EVENT_KEY_UP: {
            ++g_stats.key_ups;
            const int a = arrow(ev->key);
            if (a >= 0) { v->held[a] = 0; v->dirty = 1; }
            break;
        }
        case KOS_GFX_EVENT_FOCUS_IN:
            ++g_stats.focus_in;
            v->focused = 1;
            v->dirty = 1;
            break;
        case KOS_GFX_EVENT_FOCUS_OUT:
            // The desktop already sent KEY_UP for held keys; drop them anyway.
            ++g_stats.focus_out;
            v->focused = 0;
            kos_menu_close(&v->menu);
            v->menu_left = 0;
            for (int a = 0; a < 4; ++a) v->held[a] = 0;
            v->dirty = 1;
            break;
        case KOS_GFX_EVENT_CLOSE:
            ++g_stats.closes;
            close_view(v);
            break;
        case KOS_GFX_EVENT_OVERFLOW:
            ++g_stats.overflows;
            break;
        default:
            break;
    }
}

int main(void) {
    const int n = (kos_argc() > 1 && strcmp((const char*)kos_argv(1), "2") == 0) ? 2 : 1;
    static const uint32_t colors[2] = { 0xFF8020, 0x40A0FF };
    View views[2];
    memset(views, 0, sizeof views);

    for (int i = 0; i < n; ++i) {
        kos_gfx_window_desc_t d;
        memset(&d, 0, sizeof d);
        d.struct_size = sizeof d;
        d.abi_version = KOS_GFX_ABI_VERSION;
        d.width = W;
        d.height = H;
        d.format = KOS_GFX_FORMAT_XRGB8888;
        snprintf(d.title, sizeof d.title, n == 2 ? "gfxdemo %c" : "gfxdemo", 'A' + i);
        const int32_t r = kos_gfx_open(&d, &views[i].win);
        if (r == KOS_GFX_E_UNAVAILABLE) {
            kos_printf("gfxdemo: needs the graphical desktop (this is text mode)\n");
            return 1;
        }
        if (r != KOS_GFX_OK) {
            kos_printf("gfxdemo: cannot open a window (error %d)\n", r);
            for (int k = 0; k < i; ++k) close_view(&views[k]);
            return 1;
        }
        views[i].x1000 = (W - SQ) / 2 * 1000;
        views[i].y1000 = (H - SQ) / 2 * 1000;
        views[i].color = colors[i];
        views[i].dirty = 1;
    }
    kos_printf("gfxdemo: arrows move the square; right-click opens its menu; Esc closes\n");

    uint32_t last = kos_uptime_ms();
    for (;;) {
        int open = 0;
        for (int i = 0; i < n; ++i) open += views[i].win != 0;
        if (!open) break;

        // Everything pending, then wait for the next frame (or an event).
        kos_gfx_event_t ev;
        int32_t r;
        while ((r = kos_gfx_next_event(KOS_GFX_NO_WINDOW, &ev, 0)) > 0) on_event(views, n, &ev);
        if (r < 0) { kos_printf("gfxdemo: next_event error %d\n", r); break; }

        const uint32_t now = kos_uptime_ms();
        uint32_t dt = now - last;
        last = now;
        if (dt > 100) dt = 100;                      // after a stall, do not jump
        for (int i = 0; i < n; ++i) {
            View* v = &views[i];
            if (!v->win) continue;
            const int32_t step = (int32_t)(SPEED * dt);   // 1/1000 pixel
            const int32_t dx = (v->held[RIGHT] - v->held[LEFT]) * step;
            const int32_t dy = (v->held[DOWN] - v->held[UP]) * step;
            if (dx || dy) {
                v->x1000 += dx;
                v->y1000 += dy;
                const int32_t maxx = (W - BORDER - SQ) * 1000, maxy = (H - BORDER - SQ) * 1000;
                if (v->x1000 < BORDER * 1000) v->x1000 = BORDER * 1000;
                if (v->y1000 < BORDER * 1000) v->y1000 = BORDER * 1000;
                if (v->x1000 > maxx) v->x1000 = maxx;
                if (v->y1000 > maxy) v->y1000 = maxy;
                v->dirty = 1;
            }
            if (v->dirty) draw(v);
        }
        if (kos_gfx_next_event(KOS_GFX_NO_WINDOW, &ev, FRAME_MS) > 0) on_event(views, n, &ev);
    }

    kos_printf("gfxdemo: closed cleanly. frames %u, key downs %u (+%u repeats), key ups %u, "
               "focus in %u / out %u, close requests %u, overflows %u\n",
               g_stats.frames, g_stats.key_downs, g_stats.repeats, g_stats.key_ups,
               g_stats.focus_in, g_stats.focus_out, g_stats.closes, g_stats.overflows);
    return 0;
}
