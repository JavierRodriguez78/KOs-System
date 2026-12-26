/* Ring 3 browser chrome: built-in kos:/ pages, and read-only web pages
   (#171, phase 1) fetched by browser_net.c: https:// verified with TLS 1.3
   and Mozilla's roots, http:// only when typed, marked not secure. No
   JavaScript, no files, no cookies, no forms; images only on kos:/ pages. */
#include "gfx_demo_runtime.h"
#include "web_url.h"
#include "web_layout.h"
#include "web_assets.h"
#include "web_runtime.h"
#include "browser_net.h"
#include <kos/user_media.h>

extern const uint8_t font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");

/* The window opens maximized: its client area, W x H, comes from the
   desktop (KOS_GFX_EVENT_RESIZE), at most the largest the API allows.
   SMALL_* is the window of desktops without maximized windows. */
enum { MAX_W = KOS_GFX_MAX_WIDTH, MAX_H = KOS_GFX_MAX_HEIGHT,
       SMALL_W = KOS_USER_GFX_WIDTH, SMALL_H = KOS_USER_GFX_HEIGHT,
       VIEW_Y = 83, HISTORY = 16,
       ADDRESS = 0, BACK, FORWARD, RELOAD, STOP, GO, FIRST_LINK };
enum { INK = 0xe9f0fd, ACCENT = 0x7cead9, MUTED = 0x96a8c0, ERROR = 0xffae9f, PAPER = 0xffffff };
enum Load { IDLE, NEW, REFRESH, MOVE };
enum Badge { BADGE_NONE, BADGE_SECURE, BADGE_UNVERIFIED, BADGE_INSECURE };

struct Page { const char *url, *title, *html; size_t length; };
#define PAGE(path, title, source) {"kos:/" path, title, source, sizeof(source) - 1u}
static const struct Page pages[] = {
    PAGE("home", "Start page",
        "<section class=card><h1>Welcome to KOs</h1><p>A native browser in Ring 3.</p>"
        "<p><a href=guide>Open the offline guide</a></p>"
        "<p><a href=about>About KOs Browser</a></p>"
        "<p><a href=media>Texto e imagenes</a></p>"
        "<p>Type a web address above, such as example.com, to open a page.</p></section>"),
    PAGE("guide", "Offline guide",
        "<section class=card><h1>Offline guide</h1><p><a href=home>Start page</a></p>"
        "<p>Use Tab to select a link. Enter opens it.</p><p>Click links to navigate with the mouse.</p>"
        "<p>Alt+Left and Alt+Right move through session history.</p>"
        "<p>Ctrl+L clears the address. Esc stops loading.</p>"
        "<p>F5 reloads the document. F6 toggles viewport width.</p>"
        "<p>The mouse wheel, Page Up and Page Down scroll. End jumps to the final link.</p>"
        "<p>Built-in pages: kos:/home is the start page, kos:/guide this guide, "
        "kos:/about what the browser does, and kos:/media Spanish text with PNG and JPEG images.</p>"
        "<p>Web pages open read-only: an address without a scheme opens over HTTPS. "
        "http:// opens only when typed, and the status line marks it Not secure.</p>"
        "<p>The window opens maximized: the page uses the whole screen above the taskbar. "
        "F6 narrows the page to read long lines more easily.</p>"
        "<p>Links show in light blue. The focused one is drawn in white. "
        "The arrows on the right scroll a page longer than the window.</p>"
        "<p><a href=about>Read about the browser</a></p></section>"),
    PAGE("about", "About KOs Browser",
        "<section class=card><h1>About this browser</h1><p><strong>HTML and CSS</strong> only.</p>"
        "<p>No JavaScript, cookies or forms. HTTPS uses TLS 1.3 and Mozilla's root store.</p>"
        "<p><a href=guide>Return to the guide</a></p>"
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
/* Web pages: their own style sheets are not read (phase 1), only inline
   style attributes; black on white, as the web expects */
static const char web_author[] =
    "body{color:#111111;margin:4px}a{color:#1a4fd6}h1{margin:4px}h2{margin:3px}p{margin:3px}"
    "li{margin:1px}pre{color:#202020}";
static uint32_t frame[MAX_W * MAX_H];
static int W = SMALL_W, H = SMALL_H;
#define VIEW_H (H - 106)          /* the page, between the toolbar and the status line */
#define COLUMNS(x) ((W - (x)) / 8) /* characters that fit from x to the right edge */
static struct web_dom dom;
static struct web_css css;
static struct web_layout layout;
static char doc[WEB_DOM_INPUT_MAX];  /* the web page, as UTF-8 */
static uint32_t doc_len;
static char history[HISTORY][WEB_URL_INPUT_MAX + 1];
static struct {
    char address[WEB_URL_INPUT_MAX + 1], request[WEB_URL_INPUT_MAX + 1];
    char url[WEB_URL_INPUT_MAX + 1], title[96], status[160];
    size_t cursor, offset;
    int index, count, scroll, focus, active, narrow, move_to;
    int web, network;              /* the page came from the web; a fetch is running */
    enum Load load;
    enum Badge badge;
    uint32_t started, stepped;
    int error;
    unsigned hops;
    struct web_url first;          /* the navigation's first URL, for redirects */
} ui;

static void set_status(const char *s, int error) {
    size_t n = 0;
    for (; s[n] && n + 1 < sizeof ui.status; ++n) ui.status[n] = s[n];
    ui.status[n] = 0;
    ui.error = error;
}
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
static int layout_page(void) {
    return web_layout_build_media(&dom, &css, viewport().w, &layout, web_asset_local, (void *)ui.url) == WEB_LAYOUT_OK;
}
static void reflow(void) {
    if (!layout_page()) set_status("Page exceeds layout budget", 1);
    scroll_to(ui.scroll);
}
static void set_addr(const char *s) {
    size_t n = strlen(s);
    if (n > WEB_URL_INPUT_MAX) n = WEB_URL_INPUT_MAX;
    memcpy(ui.address, s, n);
    ui.address[n] = 0;
    ui.cursor = n; ui.offset = 0;
}
static void copy(char *out, size_t size, const char *s) {
    size_t n = 0;
    for (; s[n] && n + 1 < size; ++n) out[n] = s[n];
    out[n] = 0;
}

/* --------------------------------------------------------------- documents */

static int compute_style(void) {
    const struct web_css_input ua = {web_css_browser_defaults, web_css_browser_defaults_length};
    const struct web_css_input sheet = ui.web ? (struct web_css_input){web_author, sizeof(web_author) - 1u}
                                              : (struct web_css_input){author, sizeof(author) - 1u};
    if (web_css_compute(&dom, ua, sheet, &css) == WEB_CSS_OK) return 1;
    if (!ui.web) return 0;
    /* A page's inline styles beyond the budget: without them */
    for (unsigned i = 1; i <= dom.count; ++i) dom.nodes[i].style = 0;
    return web_css_compute(&dom, ua, sheet, &css) == WEB_CSS_OK;
}

/* Parse, style and lay out html; a page over a budget is cut at an
   earlier tag until it fits. 1 whole, 2 cut, 0 failed. */
static int build(const char *html, uint32_t n) {
    int cut = 0;
    for (unsigned tries = 0; tries < 16; ++tries) {
        if (web_dom_parse(html, n, &dom) == WEB_DOM_OK && compute_style() && layout_page()) return cut ? 2 : 1;
        if (!ui.web || n < 64) break;
        uint32_t m = n - n / 4;
        while (m > 0 && html[m] != '<') --m;      /* never inside a tag, nor a UTF-8 sequence */
        if (!m) break;
        n = m;
        cut = 1;
    }
    dom.count = dom.used = 0;
    css.count = 0;
    layout.count = layout.height = 0;
    return 0;
}

static void title_from_dom(void) {
    for (unsigned i = 1; i <= dom.count; ++i) {
        if (dom.nodes[i].kind != DOM_TITLE || !dom.nodes[i].first_child) continue;
        const struct web_dom_node *t = &dom.nodes[dom.nodes[i].first_child];
        if (t->kind != DOM_TEXT || !t->text) break;
        const char *s = dom.strings + t->text;
        size_t n = 0;
        int space = 1;
        for (; *s && n + 1 < sizeof ui.title; ++s) {
            const unsigned c = (unsigned char)*s;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                if (!space) ui.title[n++] = ' ';
                space = 1;
            } else if (c < 0x80) { ui.title[n++] = (char)c; space = 0; }
            else if (c >= 0xc0) { ui.title[n++] = '?'; space = 0; }   /* one mark per character */
        }
        while (n && ui.title[n - 1] == ' ') --n;
        ui.title[n] = 0;
        if (n) return;
        break;
    }
}

static void show_builtin(const struct Page *p) {
    ui.web = 0;
    ui.badge = BADGE_NONE;
    copy(ui.url, sizeof ui.url, p->url);
    copy(ui.title, sizeof ui.title, p->title);
    set_addr(p->url);
    ui.scroll = 0;
    ui.focus = GO;
    set_status("Ready | kos:/ page", 0);
    if (!build(p->html, (uint32_t)p->length)) set_status("Page exceeds document budget", 1);
}

/* The page's bytes as UTF-8 in doc: a declared Latin-1 charset is
   converted, and so is any byte that is not UTF-8. NUL is dropped.
   1 when the page did not fit and was cut. */
static int decode(const unsigned char *in, size_t n, const char *charset) {
    const int latin1 = !strcmp(charset, "iso-8859-1") || !strcmp(charset, "windows-1252") ||
                       !strcmp(charset, "latin1") || !strcmp(charset, "us-ascii");
    uint32_t o = 0;
    size_t i = 0;
    doc_len = 0;
    while (i < n) {
        uint32_t scalar = 0;
        int32_t k = in[i] < 0x80 ? 1 : latin1 ? 0 : kos_web_utf8(in + i, (uint32_t)(n - i > 4 ? 4 : n - i), &scalar);
        if (k > 0 && in[i] >= 0x80 && !scalar) k = 0;
        if (k <= 0) {                             /* one Latin-1 byte, as two UTF-8 bytes */
            const unsigned c = in[i] >= 0xa0 ? in[i] : '?';
            if (o + 2 > sizeof doc) { doc_len = o; return 1; }
            if (c < 0x80) doc[o++] = (char)c;
            else { doc[o++] = (char)(0xc0 | c >> 6); doc[o++] = (char)(0x80 | (c & 0x3f)); }
            ++i;
            continue;
        }
        if (o + (uint32_t)k > sizeof doc) { doc_len = o; return 1; }
        if (in[i]) { memcpy(doc + o, in + i, (size_t)k); o += (uint32_t)k; }   /* NUL dropped */
        i += (size_t)k;
    }
    doc_len = o;
    return 0;
}
/* Plain text, shown preformatted */
static int decode_text(const unsigned char *in, size_t n) {
    static const char open[] = "<pre>";
    uint32_t o = sizeof open - 1;
    memcpy(doc, open, o);
    for (size_t i = 0; i < n; ++i) {
        const char *e = in[i] == '<' ? "&lt;" : in[i] == '&' ? "&amp;" : 0;
        if (!in[i]) continue;
        const uint32_t len = e ? (uint32_t)strlen(e) : 1u;
        if (o + len > sizeof doc) { doc_len = o; return 1; }
        if (e) memcpy(doc + o, e, len);
        else doc[o] = (char)(in[i] < 0x80 ? in[i] : '?');   /* the 8x8 font is ASCII */
        o += len;
    }
    doc_len = o;
    return 0;
}

static void push_history(const char *url) {
    if (ui.count && !strcmp(history[ui.index], url)) return;   /* a reload, or the same page */
    if (ui.count) {
        if (ui.index == HISTORY - 1) {
            for (int j = 1; j < HISTORY; ++j) memcpy(history[j - 1], history[j], sizeof history[j]);
            --ui.index;
        }
        ++ui.index;
    }
    copy(history[ui.index], sizeof history[ui.index], url);
    ui.count = ui.index + 1;
}

static void secure_status(const struct browser_net_page *p, const struct web_url *u, int cut) {
    char s[sizeof ui.status];
    const char *state = p->secure ? (p->time_unverified ? "Secure, time not verified" : "Secure")
                                  : "Not secure";
    ui.badge = !p->secure ? BADGE_INSECURE : p->time_unverified ? BADGE_UNVERIFIED : BADGE_SECURE;
    if (p->status != 200)
        snprintf(s, sizeof s, "%s | %s | HTTP %u%s", state, u->host, p->status, cut ? " | page cut short" : "");
    else
        snprintf(s, sizeof s, "%s | %s%s%s%s", state, u->host, p->secure ? " | " : "", p->secure ? p->tls : "",
                 cut ? " | page cut short" : "");
    set_status(s, 0);
}

/* A fetched page: shown, or a redirect followed */
static void fetched(void) {
    const struct browser_net_page *p = browser_net_page();
    struct web_url here;
    const enum Load load = ui.load;
    if (web_url_parse(ui.request, strlen(ui.request), 0, &here) != WEB_URL_OK) {
        ui.load = IDLE; set_status("Invalid or unsupported address", 1); return;
    }
    if (p->status >= 300 && p->status < 400 && p->status != 304 && p->location[0]) {
        struct web_url next;
        const int e = browser_net_redirect(&ui.first, ui.hops, &next);
        if (e) {
            ui.load = IDLE;
            ui.network = 0;
            set_status(ui.hops >= WEB_URL_MAX_REDIRECTS ? "Too many redirects"
                       : "Redirect blocked (it leaves HTTPS, or is not a web address)", 1);
            return;
        }
        ++ui.hops;
        browser_url_text(&next, ui.request, sizeof ui.request);
        if (browser_net_begin(&next) == BROWSER_NET_FAILED) {
            ui.load = IDLE; ui.network = 0; set_status(browser_net_page()->error, 1);
        }
        return;
    }
    ui.load = IDLE;
    ui.network = 0;
    const char *mime = p->mime;
    const int html = !mime[0] || !strcmp(mime, "text/html") || !strcmp(mime, "application/xhtml+xml");
    if (!html && strcmp(mime, "text/plain")) {
        char s[sizeof ui.status];
        snprintf(s, sizeof s, "Cannot show %s content", mime);
        set_status(s, 1);
        return;
    }
    int cut = html ? decode(p->body, p->length, p->charset) : decode_text(p->body, p->length);
    ui.web = 1;
    copy(ui.url, sizeof ui.url, ui.request);
    ui.title[0] = 0;
    const int built = build(doc, doc_len);
    if (!built) {
        set_status("Page exceeds document budget", 1);
    } else {
        if (built == 2) cut = 1;
        title_from_dom();
        secure_status(p, &here, cut);
    }
    if (!ui.title[0]) copy(ui.title, sizeof ui.title, here.host);
    if (load == MOVE) ui.index = ui.move_to;
    else push_history(ui.url);
    set_addr(ui.url);
    ui.scroll = 0;
    ui.focus = GO;
}

static void cancel(void) {
    if (ui.load == IDLE) return;
    if (ui.network) browser_net_cancel();
    ui.load = IDLE;
    ui.network = 0;
    set_addr(ui.url);
    set_status("Stopped", 0);
}

static int starts(const char *s, const char *prefix) {
    for (; *prefix; ++s, ++prefix) {
        const char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if (c != *prefix) return 0;
    }
    return 1;
}

/* Start loading s: typed (an address the user entered, or history), or a
   link of the current page */
static void begin(const char *s, enum Load kind, int typed) {
    struct web_url from, to;
    char input[WEB_URL_INPUT_MAX + 1];
    if (ui.load != IDLE) cancel();
    while (*s == ' ') ++s;
    if (strlen(s) > WEB_URL_INPUT_MAX - 8) { set_status("Address exceeds URL budget", 1); return; }
    if (typed && *s && !starts(s, "kos:") && !starts(s, "http://") && !starts(s, "https://") && !strstr(s, "://"))
        snprintf(input, sizeof input, "https://%s", s);
    else
        copy(input, sizeof input, s);
    enum web_url_result r;
    if (typed) {
        r = web_url_parse(input, strlen(input), 0, &to);
        if (r == WEB_URL_OK) r = web_url_check(WEB_URL_USER_NAVIGATION, 0, 0, &to, 0);
    } else {
        r = web_url_parse(ui.url, strlen(ui.url), 0, &from);
        if (r == WEB_URL_OK) r = web_url_parse(input, strlen(input), &from, &to);
        if (r == WEB_URL_OK) r = web_url_check(WEB_URL_LINK, &from, 0, &to, 0);
        if (r == WEB_URL_BLOCKED) {
            set_status(from.scheme == WEB_URL_HTTPS ? "Blocked: the link leaves HTTPS (type it to open it)"
                                                    : "Blocked: built-in pages link only to built-in pages", 1);
            return;
        }
    }
    if (r != WEB_URL_OK) { set_status("Invalid or unsupported address", 1); return; }
    if (to.scheme == WEB_URL_KOS) {
        /* Built-in pages: a short pause, so a Stop can be tested */
        if (to.has_fragment) { set_status("Page not available | Try kos:/home", 1); return; }
        copy(ui.request, sizeof ui.request, to.path);
        ui.load = kind;
        ui.network = 0;
        ui.started = kos_uptime_ms();
        set_status("Loading local page...", 0);
        return;
    }
    if (ui.web && !typed && to.has_fragment) {      /* a place in this page */
        struct web_url here;
        if (web_url_parse(ui.url, strlen(ui.url), 0, &here) == WEB_URL_OK && !strcmp(here.host, to.host) &&
            here.port == to.port && here.scheme == to.scheme && !strcmp(here.path, to.path) &&
            here.has_query == to.has_query && !strcmp(here.query, to.query)) {
            scroll_to(0);
            return;
        }
    }
    if (!browser_url_text(&to, ui.request, sizeof ui.request)) { set_status("Address exceeds URL budget", 1); return; }
    ui.first = to;
    ui.hops = 0;
    ui.load = kind;
    ui.started = kos_uptime_ms();
    if (browser_net_begin(&to) == BROWSER_NET_FAILED) {
        ui.load = IDLE;
        set_status(browser_net_page()->error, 1);
        return;
    }
    ui.network = 1;
    char st[sizeof ui.status];
    snprintf(st, sizeof st, "Resolving %s...", to.host);
    set_status(st, 0);
}

static void finish_builtin(void) {
    const enum Load load = ui.load;
    ui.load = IDLE;
    for (unsigned i = 0; i < sizeof(pages) / sizeof(*pages); ++i) {
        if (strcmp(ui.request, pages[i].url + 4)) continue;
        const int target = ui.move_to;
        show_builtin(&pages[i]);
        if (load == MOVE) ui.index = target;
        else push_history(pages[i].url);
        if (load == REFRESH && !ui.error) set_status("Reloaded | kos:/ page", 0);
        return;
    }
    set_status("Page not available | Try kos:/home", 1);
}

static void seek(int step) {
    if (ui.load != IDLE) cancel();
    const int next = ui.index + step;
    if (next < 0 || next >= ui.count) return;
    ui.move_to = next;
    if (starts(history[next], "kos:")) {             /* built-in: at once */
        for (unsigned i = 0; i < sizeof(pages) / sizeof(*pages); ++i)
            if (!strcmp(history[next], pages[i].url)) { show_builtin(&pages[i]); ui.index = next; return; }
    }
    begin(history[next], MOVE, 1);
}

static void reload(void) { begin(ui.url, REFRESH, 1); }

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
    text(12, 68, ui.title, COLUMNS(12 + 12), ACCENT);
    const struct web_viewport port = viewport();
    if (ui.web) rect(port.x, port.y, port.w, port.h, PAPER);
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
    /* Not secure and unverified time stand out from the rest of the line */
    const int warn = ui.load == IDLE && !ui.error && (ui.badge == BADGE_INSECURE || ui.badge == BADGE_UNVERIFIED);
    text(12, H - 15, ui.status, COLUMNS(12 + 12), ui.error || warn ? ERROR : MUTED);
}
static void activate(int f) {
    if (f == ADDRESS || f == GO) begin(ui.address, NEW, 1);
    else if (f == BACK) seek(-1);
    else if (f == FORWARD) seek(1);
    else if (f == RELOAD) reload();
    else if (f == STOP) cancel();
    else if (displayed_link(f))
        begin(dom.strings + dom.nodes[f - FIRST_LINK].href, NEW, 0);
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
        else { set_addr(ui.url); ui.focus = GO; }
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

/* The fetch's progress, on the status line */
static void progress(void) {
    const struct browser_net_page *p = browser_net_page();
    struct web_url u;
    char s[sizeof ui.status];
    if (web_url_parse(ui.request, strlen(ui.request), 0, &u) != WEB_URL_OK) return;
    snprintf(s, sizeof s, "%s %s...", p->phase ? p->phase : "Loading", u.host);
    set_status(s, 0);
}

int kos_demo_main(void) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3) return 1;
    if (kos_argc() == 2 && (!strcmp(kos_argv(1), "--help") || !strcmp(kos_argv(1), "-h"))) {
        kos_printf("KOs Browser: Ring 3 (CPL3)\n");
        kos_printf("Usage: browser (built-in kos:/ pages, and read-only web pages over HTTPS)\n");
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
    show_builtin(&pages[0]);
    push_history(pages[0].url);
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
        const int r = kos_gfx_next_event(window, &e, ui.load == IDLE ? 200 : ui.network ? 1 : 20);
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
        if (ui.load != IDLE && ui.network) {
            /* The network's share: input already queued (a Stop) comes
               first, but a stream of events cannot starve the fetch */
            if (r == 0 || kos_uptime_ms() - ui.stepped >= 50) {
                ui.stepped = kos_uptime_ms();
                const char *before = browser_net_page()->phase;
                const int step = browser_net_step(15);
                if (step == BROWSER_NET_DONE) { fetched(); dirty = 1; }
                else if (step == BROWSER_NET_FAILED) {
                    ui.load = IDLE; ui.network = 0;
                    set_status(browser_net_page()->error, 1);
                    dirty = 1;
                } else if (browser_net_page()->phase != before) { progress(); dirty = 1; }
            }
            continue;
        }
        /* Built-in pages: input already queued (a Stop) comes first; a
           stream of events cannot hold a load back for more than a second. */
        const uint32_t loading = kos_uptime_ms() - ui.started;
        if (ui.load != IDLE && ((r == 0 && loading >= 180) || loading >= 1000)) { finish_builtin(); dirty = 1; }
    }
    browser_net_cancel();
    kos_gfx_close(window);
    return failure;
}
