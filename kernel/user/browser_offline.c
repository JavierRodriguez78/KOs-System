/* Ring 3 browser chrome and a fixed registry. No filesystem or network I/O. */
#include "gfx_demo_runtime.h"
#include "web_url.h"
#include "web_layout.h"
#include "web_assets.h"
#include <kos/user_media.h>

extern const uint8_t font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");

/* The window opens maximized: its client area, W x H, comes from the
   desktop (KOS_GFX_EVENT_RESIZE), at most the largest the API allows.
   SMALL_* is the window of desktops without maximized windows. */
enum { MAX_W = KOS_GFX_MAX_WIDTH, MAX_H = KOS_GFX_MAX_HEIGHT,
       SMALL_W = KOS_USER_GFX_WIDTH, SMALL_H = KOS_USER_GFX_HEIGHT,
       VIEW_Y = 83, HISTORY = 16,
       ADDRESS = 0, BACK, FORWARD, RELOAD, STOP, GO, FIRST_LINK };
enum { INK = 0xe9f0fd, ACCENT = 0x7cead9, MUTED = 0x96a8c0, ERROR = 0xffae9f };
enum Load { IDLE, NEW, REFRESH };

struct Page { const char *url, *title, *html; size_t length; };
#define PAGE(path, title, source) {"kos:/" path, title, source, sizeof(source) - 1u}
static const struct Page pages[] = {
    PAGE("home", "Start page",
        "<section class=card><h1>Welcome to KOs</h1><p>A native browser in Ring 3.</p>"
        "<p><a href=guide>Open the offline guide</a></p>"
        "<p><a href=about>About KOs Browser</a></p>"
        "<p><a href=media>Texto e imagenes</a></p></section>"),
    PAGE("guide", "Offline guide",
        "<section class=card><h1>Offline guide</h1><p><a href=home>Start page</a></p>"
        "<p>Use Tab to select a link. Enter opens it.</p><p>Click links to navigate with the mouse.</p>"
        "<p>Alt+Left and Alt+Right move through session history.</p>"
        "<p>Ctrl+L clears the address. Esc stops loading.</p>"
        "<p>F5 reloads the document. F6 toggles viewport width.</p>"
        "<p>The mouse wheel, Page Up and Page Down scroll. End jumps to the final link.</p>"
        "<p>Only built-in pages can open. History stays in memory.</p>"
        "<p>Built-in pages: kos:/home is the start page, kos:/guide this guide, "
        "kos:/about what the browser does, and kos:/media Spanish text with PNG and JPEG images.</p>"
        "<p>The window opens maximized: the page uses the whole screen above the taskbar. "
        "F6 narrows the page to read long lines more easily.</p>"
        "<p>Links show in light blue. The focused one is drawn in white. "
        "The arrows on the right scroll a page longer than the window.</p>"
        "<p><a href=about>Read about the browser</a></p></section>"),
    PAGE("about", "About KOs Browser",
        "<section class=card><h1>About this browser</h1><p><strong>HTML and CSS</strong> are local.</p>"
        "<p>No JavaScript and no Internet access.</p><p><a href=guide>Return to the guide</a></p>"
        "<p><a href=home>Return to the start page</a></p></section>"),
    PAGE("media", "Local media",
        "<section class=card><h1>Espa&#241;a</h1><p>Canci&#243;n, cig&#252;e&#241;a y caf&#233;.</p>"
        "<p><img src=assets/band.png alt='PNG no disponible'> "
        "<img src=assets/band.jpg alt='JPEG no disponible'></p>"
        "<p><img src=assets/invalid.png alt='Imagen invalida'></p>"
        "<p><img src=assets/huge.png alt='Imagen demasiado grande'></p>"
        "<p><img src=assets/missing.png alt='Imagen ausente'></p>"
        "<p><a href=home>Volver a inicio</a></p></section>")
};
#undef PAGE

static const char author[] =
    ".card{color:#e9f0fd;background-color:#22344d;border-width:2px;border-color:#587ea1;padding:5px}"
    "h1{color:#7cead9;font-size:20px;margin:2px}p{margin:2px}"
    "a{color:#a2c8ff;font-size:16px}";
static uint32_t frame[MAX_W * MAX_H];
static int W = SMALL_W, H = SMALL_H;
#define VIEW_H (H - 106)          /* the page, between the toolbar and the status line */
#define COLUMNS(x) ((W - (x)) / 8) /* characters that fit from x to the right edge */
static struct web_dom dom;
static struct web_css css;
static struct web_layout layout;
static struct {
    char address[WEB_URL_INPUT_MAX + 1], request[WEB_URL_INPUT_MAX + 1];
    size_t cursor, offset;
    int timeline[HISTORY], index, count, scroll, focus, active, narrow;
    enum Load load;
    uint32_t started;
    const char *status;
    int error;
} ui;

static void rect(int x, int y, int w, int h, uint32_t color) {
    for (int j = y; j < y + h && j < H; ++j)
        for (int i = x; i < x + w && i < W; ++i)
            frame[j * W + i] = color;
}
static void text(int x, int y, const char *s, int max, uint32_t color) {
    for (int i = 0; i < max && s[i]; ++i) {
        const unsigned c = (unsigned char)s[i];
        const uint8_t *g = font[c >= 32 && c < 128 ? c - 32 : '?' - 32];
        for (int r = 0; r < 8; ++r)
            for (int b = 0; b < 8; ++b)
                if (g[r] & (1u << b)) rect(x + i * 8 + b, y + r, 1, 1, color);
    }
}
static const struct Page *current(void) { return &pages[ui.timeline[ui.index]]; }
static struct web_viewport viewport(void) {
    const int wide = W - 46 < WEB_LAYOUT_MAX_WIDTH ? W - 46 : WEB_LAYOUT_MAX_WIDTH;
    return (struct web_viewport){10, VIEW_Y, ui.narrow ? 184 : wide, VIEW_H};
}
static int max_scroll(void) { return web_layout_scroll(&layout, VIEW_H, WEB_LAYOUT_MAX_HEIGHT); }
static void scroll_to(int n) { ui.scroll = web_layout_scroll(&layout, VIEW_H, n); }
static int displayed_link(int f) {
    int node = f - FIRST_LINK;
    return node > 1 && node <= dom.count && dom.nodes[node].kind == DOM_A && dom.nodes[node].href &&
           web_layout_anchor_y(&layout, (uint16_t)node) >= 0;
}
static void reflow(void) {
    if (web_layout_build_media(&dom, &css, viewport().w, &layout, web_asset_local, (void *)current()->url) != WEB_LAYOUT_OK) {
        ui.status = "Page exceeds layout budget"; ui.error = 1;
    }
    scroll_to(ui.scroll);
}
static void set_addr(const char *s) {
    size_t n = strlen(s);
    memcpy(ui.address, s, n + 1);
    ui.cursor = n; ui.offset = 0;
}
static void show_page(void) {
    set_addr(current()->url);
    ui.scroll = 0;
    ui.focus = GO;
    ui.status = "Ready | Offline: kos:/ only";
    ui.error = 0;
    const struct Page *p = current();
    if (web_dom_parse(p->html, (uint32_t)p->length, &dom) != WEB_DOM_OK ||
        web_css_compute(&dom,
            (struct web_css_input){web_css_browser_defaults, web_css_browser_defaults_length},
            (struct web_css_input){author, sizeof(author) - 1u}, &css) != WEB_CSS_OK) {
        layout.count = layout.height = 0;
        ui.status = "Page exceeds document budget"; ui.error = 1;
    } else reflow();
}
static void cancel(void) {
    if (ui.load == IDLE) return;
    ui.load = IDLE;
    set_addr(current()->url);
    ui.status = "Stopped | Offline";
    ui.error = 0;
}
static void seek(int step) {
    if (ui.load != IDLE) cancel();
    int next = ui.index + step;
    if (next >= 0 && next < ui.count) { ui.index = next; show_page(); }
}
static void begin(const char *s, enum Load kind) {
    const size_t n = strlen(s);
    if (n > WEB_URL_INPUT_MAX) {
        ui.load = IDLE; ui.status = "Address exceeds URL budget"; ui.error = 1; return;
    }
    memcpy(ui.request, s, n + 1);
    ui.load = kind;
    ui.started = kos_uptime_ms();
    ui.status = "Loading local page...";
    ui.error = 0;
}
static void finish(void) {
    struct web_url from, to;
    const char *active = current()->url;
    const enum Load load = ui.load;
    ui.load = IDLE;
    enum web_url_result result = web_url_parse(active, strlen(active), 0, &from);
    if (result == WEB_URL_OK)
        result = web_url_parse(ui.request, strlen(ui.request), &from, &to);
    if (result == WEB_URL_OK && to.scheme == WEB_URL_KOS && !to.has_fragment &&
        web_url_check(WEB_URL_LINK, &from, 0, &to, 0) == WEB_URL_OK) {
        for (unsigned i = 0; i < sizeof(pages) / sizeof(*pages); ++i) {
            if (strcmp(to.path, pages[i].url + 4)) continue;
            if (load == NEW && (int)i != ui.timeline[ui.index]) {
                if (ui.index == HISTORY - 1) {
                    for (int j = 1; j < HISTORY; ++j) ui.timeline[j - 1] = ui.timeline[j];
                    --ui.index;
                }
                ui.timeline[++ui.index] = (int)i;
                ui.count = ui.index + 1;
            }
            show_page();
            if (load == REFRESH && !ui.error) ui.status = "Reloaded | Offline";
            return;
        }
    }
    ui.error = 1;
    ui.status = result == WEB_URL_OK
        ? (to.scheme == WEB_URL_KOS ? "Page not available | Try kos:/home"
                                    : "Internet disabled | Only kos:/ pages")
        : "Invalid or unsupported address";
}

static const char *const labels[] = {"Back", "Next", "Reload", "Stop", "Go"};
static void paint(void) {
    rect(0, 0, W, H, 0x121c2c);
    rect(0, 0, W, 2, ui.active ? 0x37bfae : 0x435169);
    rect(10, 9, W - 20, 24, ui.focus == ADDRESS && ui.active ? 0x315070 : 0x243650);
    if (ui.cursor < ui.offset) ui.offset = ui.cursor;
    const size_t visible = (size_t)COLUMNS(18 + 10);
    if (ui.cursor - ui.offset >= visible) ui.offset = ui.cursor - (visible - 1);
    text(18, 17, ui.address + ui.offset, (int)visible, INK);
    if (ui.focus == ADDRESS && ui.active)
        rect(18 + (int)(ui.cursor - ui.offset) * 8, 26, 7, 1, ACCENT);
    for (int i = BACK; i <= GO; ++i) {
        int x = 10 + (i - BACK) * 60;
        const int disabled = (i == BACK && ui.index == 0) ||
            (i == FORWARD && ui.index + 1 == ui.count) || (i == STOP && ui.load == IDLE);
        rect(x, 38, 56, 21, i == ui.focus && ui.active ? 0x375979 : 0x23364f);
        text(x + 6, 45, labels[i - BACK], 7, disabled ? MUTED : INK);
    }

    rect(0, 64, W, H - 87, 0x192740);
    text(12, 68, current()->title, COLUMNS(12 + 12), ACCENT);
    const struct web_viewport port = viewport();
    (void)web_layout_paint(&layout, port, ui.scroll,
        ui.active && displayed_link(ui.focus) ? (uint16_t)(ui.focus - FIRST_LINK) : 0,
        (struct web_surface){frame, W, H}, font);
    if (max_scroll()) {
        rect(W - 30, VIEW_Y, 22, 23, 0x375979);
        rect(W - 30, VIEW_Y + VIEW_H - 23, 22, 23, 0x375979);
        text(W - 23, VIEW_Y + 7, "^", 1, INK);
        text(W - 23, VIEW_Y + VIEW_H - 15, "v", 1, INK);
        rect(W - 21, VIEW_Y + 29 + ui.scroll * (VIEW_H - 82) / max_scroll(), 4, 24, ACCENT);
    }
    text(12, H - 15, ui.status, COLUMNS(12 + 12), ui.error ? ERROR : MUTED);
}
static void activate(int f) {
    if (f == ADDRESS || f == GO) begin(ui.address, NEW);
    else if (f == BACK) seek(-1);
    else if (f == FORWARD) seek(1);
    else if (f == RELOAD) begin(current()->url, REFRESH);
    else if (f == STOP) cancel();
    else if (displayed_link(f))
        begin(dom.strings + dom.nodes[f - FIRST_LINK].href, NEW);
}
static void tab(int back) {
    const int limit = FIRST_LINK + dom.count + 1;
    do {
        ui.focus = (ui.focus + (back ? limit - 1 : 1)) % limit;
    } while (ui.focus >= FIRST_LINK && !displayed_link(ui.focus));
    if (displayed_link(ui.focus)) {
        const int y = web_layout_anchor_y(&layout, (uint16_t)(ui.focus - FIRST_LINK));
        if (y < ui.scroll || y + 20 > ui.scroll + VIEW_H) scroll_to(y);
    }
}

static void mouse(int x, int y) {
    if (x >= 10 && x < W - 8 && y >= 9 && y < 33) {
        ui.focus = ADDRESS;
        const size_t n = strlen(ui.address);
        const size_t at = ui.offset + (x > 18 ? (size_t)(x - 18) / 8 : 0);
        ui.cursor = at < n ? at : n;
    } else if (x >= 10 && x < 310 && (x - 10) % 60 < 56 && y >= 38 && y < 59) {
        ui.focus = BACK + (x - 10) / 60;
        activate(ui.focus);
    } else if (y >= VIEW_Y && y < VIEW_Y + VIEW_H) {
        if (x >= W - 30 && x < W - 8 && max_scroll()) {
            if (y < VIEW_Y + 23) scroll_to(ui.scroll - 22);
            if (y >= VIEW_Y + VIEW_H - 23) scroll_to(ui.scroll + 22);
        } else {
            const uint16_t link = web_layout_hit(&layout, viewport(), ui.scroll, x, y);
            if (link) {
                ui.focus = FIRST_LINK + link;
                activate(ui.focus);
            }
        }
    }
}

static void key(const kos_gfx_event_t *e) {
    const unsigned k = e->key, mods = e->modifiers;
    if ((mods & KOS_GFX_MOD_CTRL) && k == 'l') { set_addr(""); ui.focus = ADDRESS; }
    else if ((mods & KOS_GFX_MOD_ALT) && k == KOS_GFX_KEY_LEFT) seek(-1);
    else if ((mods & KOS_GFX_MOD_ALT) && k == KOS_GFX_KEY_RIGHT) seek(1);
    else if (k == KOS_GFX_KEY_ESCAPE) {
        if (ui.load != IDLE) cancel();
        else { set_addr(current()->url); ui.focus = GO; }
    }
    else if (k == KOS_GFX_KEY_F1 + 4) activate(RELOAD);
    else if (k == KOS_GFX_KEY_F1 + 5) { ui.narrow = !ui.narrow; reflow(); }
    else if (k == KOS_GFX_KEY_TAB) tab((mods & KOS_GFX_MOD_SHIFT) != 0);
    else if (k == KOS_GFX_KEY_ENTER || (k == KOS_GFX_KEY_SPACE && ui.focus != ADDRESS))
        activate(ui.focus);
    else if (k == KOS_GFX_KEY_PAGEUP) scroll_to(ui.scroll - VIEW_H + 20);
    else if (k == KOS_GFX_KEY_PAGEDOWN) scroll_to(ui.scroll + VIEW_H - 20);
    else if (ui.focus == ADDRESS && !(mods & (KOS_GFX_MOD_CTRL | KOS_GFX_MOD_ALT))) {
        size_t n = strlen(ui.address), c = ui.cursor;
        if (k == KOS_GFX_KEY_LEFT && c) --ui.cursor;
        else if (k == KOS_GFX_KEY_RIGHT && c < n) ++ui.cursor;
        else if (k == KOS_GFX_KEY_HOME) ui.cursor = 0;
        else if (k == KOS_GFX_KEY_END) ui.cursor = n;
        else if ((k == KOS_GFX_KEY_BACKSPACE && c) || (k == KOS_GFX_KEY_DELETE && c < n)) {
            if (k == KOS_GFX_KEY_BACKSPACE) c = --ui.cursor;
            for (size_t i = c; i < n; ++i) ui.address[i] = ui.address[i + 1];
        } else if (e->text >= 33 && e->text < 127 && n < WEB_URL_INPUT_MAX) {
            for (size_t i = n + 1; i > c; --i) ui.address[i] = ui.address[i - 1];
            ui.address[ui.cursor++] = (char)e->text;
        }
    } else if (k == KOS_GFX_KEY_UP) scroll_to(ui.scroll - 20);
    else if (k == KOS_GFX_KEY_DOWN) scroll_to(ui.scroll + 20);
    else if (k == KOS_GFX_KEY_HOME) scroll_to(0);
    else if (k == KOS_GFX_KEY_END) scroll_to(max_scroll());
}

int kos_demo_main(void) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3) return 1;
    if (kos_argc() == 2 && (!strcmp(kos_argv(1), "--help") || !strcmp(kos_argv(1), "-h"))) {
        kos_printf("KOs Browser: Ring 3 (CPL3)\n");
        kos_printf("Usage: browser (local kos:/ pages only)\n");
        return 0;
    }
    kos_gfx_window_desc_t desc = {sizeof(desc), KOS_GFX_ABI_VERSION, MAX_W, MAX_H,
                                    KOS_GFX_FORMAT_XRGB8888, KOS_GFX_WINDOW_MAXIMIZED, "KOs Browser"};
    kos_gfx_window_t window;
    int32_t opened = kos_gfx_open(&desc, &window);
    if (opened == KOS_GFX_OK) {
        /* The desktop's first event is the size it chose */
        kos_gfx_event_t e;
        if (kos_gfx_next_event(window, &e, 2000) != 1 || e.type != KOS_GFX_EVENT_RESIZE ||
            KOS_GFX_RESIZE_W(e) < SMALL_W || KOS_GFX_RESIZE_W(e) > MAX_W ||   /* never below */
            KOS_GFX_RESIZE_H(e) < SMALL_H || KOS_GFX_RESIZE_H(e) > MAX_H) {   /* the layout's size */
            kos_gfx_close(window);
            opened = KOS_GFX_E_UNSUPPORTED;
        } else {
            W = (int)KOS_GFX_RESIZE_W(e);
            H = (int)KOS_GFX_RESIZE_H(e);
        }
    }
    if (opened == KOS_GFX_E_UNSUPPORTED) {          /* an older desktop: the small window */
        desc.width = SMALL_W; desc.height = SMALL_H; desc.flags = 0;
        opened = kos_gfx_open(&desc, &window);
    }
    if (opened != KOS_GFX_OK) {
        kos_printf("browser: graphical desktop required\n");
        return 1;
    }
    ui.count = 1;
    show_page();
    int dirty = 1, failure = 0;
    for (;;) {
        if (dirty) {
            paint();
            const kos_gfx_surface_t surface = {sizeof(surface), KOS_GFX_FORMAT_XRGB8888, (uint32_t)W, (uint32_t)H,
                                               (uint32_t)W * 4u, (uint32_t)(W * H) * 4u, frame};
            if (kos_gfx_present(window, &surface) < 0) { failure = 1; break; }
            dirty = 0;
        }
        kos_gfx_event_t e;
        const int r = kos_gfx_next_event(window, &e, ui.load == IDLE ? 200 : 20);
        if (r < 0) { failure = 1; break; }
        if (r > 0) {
            if (e.type == KOS_GFX_EVENT_CLOSE) break;
            if (e.type == KOS_GFX_EVENT_KEY_DOWN) { key(&e); dirty = 1; }
            if (e.type == KOS_GFX_EVENT_FOCUS_IN || e.type == KOS_GFX_EVENT_FOCUS_OUT) {
                ui.active = e.type == KOS_GFX_EVENT_FOCUS_IN; dirty = 1;
            }
            if (e.type == KOS_GFX_EVENT_MOUSE_WHEEL) {      /* three lines a notch */
                const int before = ui.scroll;
                scroll_to(ui.scroll - KOS_GFX_WHEEL(e) * 3 * 22);
                dirty |= ui.scroll != before;
            }
            if (e.type == KOS_GFX_EVENT_MOUSE_DOWN && KOS_GFX_MOUSE_BUTTON(e) == KOS_GFX_BUTTON_LEFT) {
                mouse(KOS_GFX_MOUSE_X(e), KOS_GFX_MOUSE_Y(e)); dirty = 1;
            }
        }
        /* Yield to the event loop between submission and local lookup. */
        /* Input already queued (a Stop) comes first; a stream of events
           cannot hold a load back for more than a second. */
        const uint32_t loading = kos_uptime_ms() - ui.started;
        if (ui.load != IDLE && ((r == 0 && loading >= 180) || loading >= 1000)) { finish(); dirty = 1; }
    }
    kos_gfx_close(window);
    return failure;
}
