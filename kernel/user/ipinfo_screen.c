/* ipinfo's window and kcurses panel: see ipinfo_screen.h */
#include <stdint.h>
#include <stddef.h>
/* The compiler's stdint.h already defined these types (built as Mbed TLS is) */
#define LIBC__STDINT_H
#pragma GCC diagnostic ignored "-Wunused-function"   /* diagnostic_io.h's other helpers */
#include "diagnostic_io.h"
#include <kos/user_media.h>
#include <kos/kcurses.h>
#include <lib/libc/keys.h>
#include "ipinfo_screen.h"
#include "ipinfo_view.h"

static uint32_t chars(const char* s) { return length(s); }   /* (parameters below are called length) */

static enum ipinfo_screen_mode mode;
static int cancelled;
static unsigned offset;          /* the first line shown */
static ipinfo_line lines[1024];
static unsigned line_count, visible;
static ipinfo_layout_info info;

static void layout(const char* report, uint32_t length, unsigned columns, unsigned rows) {
    line_count = ipinfo_layout(report, length, columns, lines, sizeof lines / sizeof lines[0], &info);
    visible = rows;
    if (offset + visible > line_count) offset = line_count > visible ? line_count - visible : 0;
}

/* One step of scrolling: lines, a page (+-1000), or the ends (+-100000) */
static int scroll(int by) {
    const unsigned before = offset;
    const unsigned last = line_count > visible ? line_count - visible : 0;
    const int page = visible > 1 ? (int)visible - 1 : 1;
    if (by == 1000 || by == -1000) by = by > 0 ? page : -page;
    if (by < 0) offset = (unsigned)-by > offset ? 0 : offset - (unsigned)-by;
    else offset = offset + (unsigned)by > last ? last : offset + (unsigned)by;
    return offset != before;
}

static void number(char* out, uint32_t* n, uint32_t v) {
    char digits[11]; unsigned k = 0;
    do { digits[k++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (k) out[(*n)++] = digits[--k];
    out[*n] = 0;
}

/* "12-34 of 80", or "" when everything fits */
static void position(char* out) {
    uint32_t n = 0;
    out[0] = 0;
    if (line_count <= visible) return;
    number(out, &n, offset + 1); out[n++] = '-';
    number(out, &n, offset + visible < line_count ? offset + visible : line_count);
    out[n++] = ' '; out[n++] = 'o'; out[n++] = 'f'; out[n++] = ' ';
    number(out, &n, line_count);
}

/* ---- The kcurses panel (a text console) ------------------------------- */

static kos_kcurses_t panel;

static uint8_t panel_tone(uint8_t tone) {
    switch (tone) {
    case IPINFO_TONE_GOOD: return 0x0a;
    case IPINFO_TONE_BAD: return 0x0c;
    case IPINFO_TONE_WARN: return 0x0e;
    case IPINFO_TONE_MUTED: return 0x07;
    default: return 0x0f;
    }
}

static unsigned panel_span(unsigned x, unsigned y, const char* s, unsigned n, uint8_t attr) {
    for (unsigned i = 0; i < n; ++i) kcurses_put(&panel, x + i, y, s[i], attr);
    return x + n;
}

static void panel_draw(const char* report, uint32_t length, const char* status) {
    kos_top_panel_info_t q;
    if (kcurses_query(&q) != KOS_SC_OK) return;
    const unsigned cols = q.cols < KOS_TOP_COLS ? q.cols : KOS_TOP_COLS;
    const unsigned rows = q.rows < KOS_TOP_ROWS ? q.rows : KOS_TOP_ROWS;
    layout(report, length, cols - 2, rows - 3);
    kcurses_begin(&panel, cols, rows, 0x07);
    /* The title bar, and what ipinfo is doing or what it took */
    kcurses_fill(&panel, 0, 0x1f);
    unsigned x = kcurses_text(&panel, 1, 0, "KOs ipinfo", 0x1e);
    x = kcurses_text(&panel, x, 0, " | ", 0x17);
    panel_span(x, 0, info.target ? info.target : "", info.target ? info.target_length : 0, 0x1f);
    kcurses_text(&panel, cols > 22 ? cols - 22 : 0, 0, "DNS RDAP WHOIS TLS", 0x17);
    if (status) {
        x = kcurses_text(&panel, 1, 1, status, 0x0e);
    } else if (info.footer) {
        x = kcurses_text(&panel, 1, 1, "Done: ", 0x0a);
        panel_span(x, 1, info.footer, info.footer_length, 0x07);
    }
    /* The report */
    for (unsigned i = 0; i < visible && offset + i < line_count; ++i) {
        const ipinfo_line* l = &lines[offset + i];
        const unsigned y = 2 + i;
        switch (l->kind) {
        case IPINFO_LINE_HEAD:
            kcurses_fill(&panel, y, 0x30);
            panel_span(1, y, l->text, l->text_length, 0x30);
            if (l->label_length) panel_span(cols - 1 - l->label_length, y, l->label, l->label_length, 0x31);
            break;
        case IPINFO_LINE_FIELD:
            x = panel_span(2, y, l->label, l->label_length, 0x0b);
            panel_span(2 + IPINFO_LABEL_COLUMNS + 1, y, l->text, l->text_length, panel_tone(l->tone));
            break;
        case IPINFO_LINE_MORE:
            panel_span(2 + IPINFO_LABEL_COLUMNS + 1, y, l->text, l->text_length, panel_tone(l->tone));
            break;
        case IPINFO_LINE_LIST:
            panel_span(2, y, l->text, l->text_length, 0x0f);
            break;
        case IPINFO_LINE_TEXT:
            panel_span(2 + 2u * l->level, y, l->text, l->text_length, panel_tone(l->tone));
            break;
        default: break;
        }
    }
    /* Keys, and where the view is */
    char where[32];
    kcurses_fill(&panel, rows - 1, 0x70);
    kcurses_text(&panel, 1, rows - 1, status ? "Q stops" : "Up/Down PgUp/PgDn Home/End scroll | Q exits", 0x70);
    position(where);
    kcurses_text(&panel, cols - 1 - chars(where), rows - 1, where, 0x70);
    (void)kcurses_present(&panel);
}

/* Keys waiting in the console; 1 when the view must be drawn again */
static int panel_keys(void) {
    int redraw = 0;
    for (unsigned i = 0; i < 16; ++i) {
        const int32_t k = kcurses_key();
        if (k < 0) break;
        if (k == 'q' || k == 'Q' || k == 27 || k == 3) { cancelled = 1; return 0; }
        if (k == (uint8_t)KOS_KEY_UP) redraw |= scroll(-1);
        else if (k == (uint8_t)KOS_KEY_DOWN) redraw |= scroll(1);
        else if (k == (uint8_t)KOS_KEY_PAGEUP) redraw |= scroll(-1000);
        else if (k == (uint8_t)KOS_KEY_PAGEDOWN || k == ' ') redraw |= scroll(1000);
        else if (k == (uint8_t)KOS_KEY_HOME) redraw |= scroll(-100000);
        else if (k == (uint8_t)KOS_KEY_END) redraw |= scroll(100000);
    }
    return redraw;
}

/* ---- The window (graphical desktop) ----------------------------------- */

extern const uint8_t ipinfo_font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");
enum { WIN_W = 1040, WIN_H = 720, LINE_H = 14, HEADER_H = 46, FOOTER_H = 22, MARGIN = 14, PAD = 12 };
static uint32_t pixels[WIN_W * WIN_H];
static uint32_t window, width, height;

enum {
    C_PAGE = 0x0b1118, C_BAR = 0x15263a, C_CARD = 0x121b26, C_CARD_HEAD = 0x1b3148, C_STRIPE = 0x38bdf8,
    C_TITLE = 0x7dd3fc, C_INK = 0xdbe4ee, C_WHITE = 0xf8fafc, C_LABEL = 0x7dd3fc, C_MUTED = 0x8aa0b8,
    C_GOOD = 0x4ade80, C_BAD = 0xf87171, C_WARN = 0xfacc15, C_TRACK = 0x1b2633, C_THUMB = 0x46607a,
};

static void rect(unsigned x, unsigned y, unsigned w, unsigned h, uint32_t color) {
    for (unsigned ry = y; ry < y + h && ry < height; ++ry)
        for (unsigned rx = x; rx < x + w && rx < width; ++rx) pixels[ry * width + rx] = color;
}

/* Text from the 8x8 font, at a scale, optionally bold (drawn twice) */
static unsigned text(unsigned x, unsigned y, const char* s, unsigned n, uint32_t color, unsigned scale, int bold) {
    for (unsigned i = 0; i < n && s[i]; ++i, x += 8 * scale) {
        if (x + 8 * scale > width) break;
        unsigned c = (unsigned char)s[i];
        if (c < 32 || c > 126) c = '?';
        const uint8_t* g = ipinfo_font[c - 32];
        for (unsigned r = 0; r < 8; ++r)
            for (unsigned b = 0; b < 8; ++b)
                if (g[r] & (1u << b)) {
                    rect(x + b * scale, y + r * scale, scale, scale, color);
                    if (bold) rect(x + b * scale + 1, y + r * scale, scale, scale, color);
                }
    }
    return x;
}

static uint32_t window_tone(uint8_t tone) {
    switch (tone) {
    case IPINFO_TONE_GOOD: return C_GOOD;
    case IPINFO_TONE_BAD: return C_BAD;
    case IPINFO_TONE_WARN: return C_WARN;
    case IPINFO_TONE_MUTED: return C_MUTED;
    default: return C_INK;
    }
}

static void window_draw(const char* report, uint32_t length, const char* status) {
    const unsigned card_x = MARGIN, card_w = width - 2 * MARGIN - 10;
    const unsigned body_y = HEADER_H + 8, body_h = height - HEADER_H - 8 - FOOTER_H - 4;
    layout(report, length, (card_w - 2 * PAD) / 8, body_h / LINE_H);
    rect(0, 0, width, height, C_PAGE);
    /* Header: the name asked, and what ipinfo is doing or what it took */
    rect(0, 0, width, HEADER_H, C_BAR);
    unsigned x = text(MARGIN, 8, "ipinfo", 6, C_TITLE, 2, 0);
    if (info.target) text(x + 16, 8, info.target, info.target_length, C_WHITE, 2, 0);
    if (status) text(MARGIN, 30, status, chars(status), C_WARN, 1, 0);
    else if (info.footer) {
        x = text(MARGIN, 30, "Done: ", 6, C_GOOD, 1, 0);
        text(x, 30, info.footer, info.footer_length, C_MUTED, 1, 0);
    }
    static const char sources[] = "DNS  RDAP  WHOIS  TLS";
    text(width - MARGIN - 8 * (sizeof sources - 1), 30, sources, sizeof sources - 1, C_MUTED, 1, 0);
    /* The report: each section a card */
    for (unsigned i = 0; i < visible && offset + i < line_count; ++i) {
        const ipinfo_line* l = &lines[offset + i];
        const unsigned y = body_y + i * LINE_H, ty = y + (LINE_H - 8) / 2, tx = card_x + PAD;
        if (l->kind == IPINFO_LINE_BLANK) continue;
        if (l->kind == IPINFO_LINE_HEAD) {
            rect(card_x, y, card_w, LINE_H, C_CARD_HEAD);
            rect(card_x, y, 3, LINE_H, C_STRIPE);
            text(tx, ty, l->text, l->text_length, C_WHITE, 1, 1);
            if (l->label_length)
                text(card_x + card_w - PAD - 8u * l->label_length, ty, l->label, l->label_length, C_MUTED, 1, 0);
            continue;
        }
        rect(card_x, y, card_w, LINE_H, C_CARD);
        switch (l->kind) {
        case IPINFO_LINE_FIELD:
            text(tx, ty, l->label, l->label_length, C_LABEL, 1, 0);
            /* fall through */
        case IPINFO_LINE_MORE:
            text(tx + 8 * (IPINFO_LABEL_COLUMNS + 1), ty, l->text, l->text_length, window_tone(l->tone), 1, 0);
            break;
        case IPINFO_LINE_LIST:
            text(tx, ty, l->text, l->text_length, C_WHITE, 1, 1);
            break;
        default:
            text(tx + 16u * l->level, ty, l->text, l->text_length, window_tone(l->tone), 1, 0);
            break;
        }
    }
    /* Scroll bar */
    if (line_count > visible) {
        const unsigned track_x = width - MARGIN + 2, track_h = visible * LINE_H;
        rect(track_x, body_y, 6, track_h, C_TRACK);
        unsigned thumb = track_h * visible / line_count;
        if (thumb < 16) thumb = 16;
        const unsigned top = (track_h - thumb) * offset / (line_count - visible);
        rect(track_x, body_y + top, 6, thumb, C_THUMB);
    }
    /* Footer: the keys, and where the view is */
    char where[32];
    rect(0, height - FOOTER_H, width, FOOTER_H, C_BAR);
    static const char keys[] = "Up/Down, PgUp/PgDn, Home/End or the wheel scroll | Q or Esc closes";
    static const char stop[] = "Q or Esc stops";
    text(MARGIN, height - FOOTER_H + 7, status ? stop : keys, status ? sizeof stop - 1 : sizeof keys - 1, C_MUTED, 1, 0);
    position(where);
    text(width - MARGIN - 8 * chars(where), height - FOOTER_H + 7, where, chars(where), C_MUTED, 1, 0);
    const kos_gfx_surface_t surface = {sizeof(surface), KOS_GFX_FORMAT_XRGB8888, width, height,
                                       width * 4, width * height * 4, pixels};
    /* The desktop creates the window in its own time: call() retries E_AGAIN */
    if (call(KOS_SC_GFX_PRESENT, window, (uint32_t)&surface, sizeof(surface)) < 0) cancelled = 1;
}

/* Events waiting for the window; 1 when it must be drawn again */
static int window_events(void) {
    int redraw = 0;
    for (unsigned i = 0; i < 32; ++i) {
        kos_gfx_event_t ev;
        const int32_t r = kos_user_gfx_event(window, &ev);
        if (r == KOS_SC_E_AGAIN || r == 0) break;
        if (r < 0 || ev.type == KOS_GFX_EVENT_CLOSE) { cancelled = 1; return 0; }
        if (ev.type == KOS_GFX_EVENT_RESIZE) {
            const uint32_t w = KOS_GFX_RESIZE_W(ev), h = KOS_GFX_RESIZE_H(ev);
            if (w >= 320 && h >= 200 && w <= WIN_W && h <= WIN_H) { width = w; height = h; redraw = 1; }
        } else if (ev.type == KOS_GFX_EVENT_MOUSE_WHEEL) {
            redraw |= scroll(KOS_GFX_WHEEL(ev) > 0 ? -3 : 3);
        } else if (ev.type == KOS_GFX_EVENT_KEY_DOWN) {
            /* Enter launched the command and may still repeat here: only Q and Esc close */
            if (ev.text == 'q' || ev.text == 'Q' || ev.key == KOS_GFX_KEY_ESCAPE ||
                (ev.key == 'c' && (ev.modifiers & KOS_GFX_MOD_CTRL))) { cancelled = 1; return 0; }
            if (ev.key == KOS_GFX_KEY_UP) redraw |= scroll(-1);
            else if (ev.key == KOS_GFX_KEY_DOWN) redraw |= scroll(1);
            else if (ev.key == KOS_GFX_KEY_PAGEUP) redraw |= scroll(-1000);
            else if (ev.key == KOS_GFX_KEY_PAGEDOWN || ev.key == KOS_GFX_KEY_SPACE) redraw |= scroll(1000);
            else if (ev.key == KOS_GFX_KEY_HOME) redraw |= scroll(-100000);
            else if (ev.key == KOS_GFX_KEY_END) redraw |= scroll(100000);
        }
    }
    return redraw;
}

/* ---- Choosing, drawing, waiting ---------------------------------------- */

enum ipinfo_screen_mode ipinfo_screen_open(int text_only) {
    mode = IPINFO_SCREEN_PLAIN;
    if (text_only) return mode;
    const int32_t features = kos_user_media_features();
    if (features >= 0 && (features & KOS_USER_MEDIA_GFX)) {
        const kos_gfx_window_desc_t desc = {sizeof(desc), KOS_GFX_ABI_VERSION, WIN_W, WIN_H,
                                            KOS_GFX_FORMAT_XRGB8888, KOS_GFX_WINDOW_MAXIMIZED, "KOs ipinfo"};
        const int32_t h = kos_user_gfx_open(&desc);
        if (h <= 0) return mode;
        window = (uint32_t)h;
        /* A maximized window's size comes as its first event */
        for (unsigned i = 0; i < 200 && !width; ++i) {
            (void)window_events();
            if (!width) (void)ping_sleep(1);
        }
        if (!width) { (void)kos_user_gfx_close(window); window = 0; return mode; }
        cancelled = 0;
        return mode = IPINFO_SCREEN_WINDOW;
    }
    kos_top_panel_info_t q;
    if (kcurses_query(&q) == KOS_SC_OK && q.rows >= 10 && q.cols >= 40) mode = IPINFO_SCREEN_PANEL;
    return mode;
}

void ipinfo_screen_show(const char* report, uint32_t length, const char* status) {
    if (mode == IPINFO_SCREEN_WINDOW) { (void)window_events(); if (!cancelled) window_draw(report, length, status); }
    else if (mode == IPINFO_SCREEN_PANEL) { (void)panel_keys(); if (!cancelled) panel_draw(report, length, status); }
}

int ipinfo_screen_cancelled(void) { return cancelled; }

void ipinfo_screen_wait(const char* report, uint32_t length) {
    if (mode == IPINFO_SCREEN_PLAIN || cancelled) return;
    if (mode == IPINFO_SCREEN_WINDOW) window_draw(report, length, 0);
    else panel_draw(report, length, 0);
    while (!cancelled) {
        const int redraw = mode == IPINFO_SCREEN_WINDOW ? window_events() : panel_keys();
        if (cancelled) break;
        if (redraw) {
            if (mode == IPINFO_SCREEN_WINDOW) window_draw(report, length, 0);
            else panel_draw(report, length, 0);
        }
        if (!ping_sleep(1)) break;
    }
}

void ipinfo_screen_close(void) {
    if (mode == IPINFO_SCREEN_WINDOW && window) (void)kos_user_gfx_close(window);
    window = 0;
}
