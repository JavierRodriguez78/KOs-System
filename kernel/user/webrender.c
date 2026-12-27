/* KOs Browser's renderer (#171, phase 2): one isolated Ring 3 process per
   document, started by the kernel for the browser (kos/web_render_ipc.h).
   It parses, styles, lays out and paints the page it is sent, and runs its
   scripts (#162, #167, webrender_js.h); their external sources and fetches
   come through the browser, from the page's origin only (#172). The only
   system calls it may make are its channel's, the clock, sleep and exit. It never opens files, the
   network, a window or a console. */
#include <kos/web_render_ipc.h>
#include <kos/gfx.h>
#include "gfx_demo_runtime.h"
#include "web_layout.h"
#include "web_page_css.h"
#include "web_assets.h"
#include "web_runtime.h"
#include "js_runtime.h"
#include "webrender_js.h"
#include "js_dom.h"

extern const uint8_t font[96][8] __asm__("_ZN3kos3gfx13kFont8x8BasicE");

enum { BACKGROUND = 0x192740, PAPER = 0xffffff };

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
        "kos:/about what the browser does, kos:/media Spanish text with PNG and JPEG images, "
        "kos:/javascript how pages run scripts, and kos:/javascript-dom a page its scripts change.</p>"
        "<p>Web pages open read-only: an address without a scheme opens over HTTPS. "
        "http:// opens only when typed, and the status line marks it Not secure.</p>"
        "<p>Web pages run their scripts. Scripts load and fetch only from the page's own site.</p>"
        "<p>The window opens maximized: the page uses the whole screen above the taskbar. "
        "F6 narrows the page to read long lines more easily.</p>"
        "<p>Links show in light blue. The focused one is drawn in white. "
        "The arrows on the right scroll a page longer than the window.</p>"
        "<p><a href=about>Read about the browser</a></p></section>"),
    PAGE("about", "About KOs Browser",
        "<section class=card><h1>About this browser</h1><p><strong>HTML, CSS and JavaScript</strong>.</p>"
        "<p>Scripts change the page: its document, events and timers. They fetch only from the page's own site. "
        "No cookies, and forms are never sent. "
        "HTTPS uses TLS 1.3 and Mozilla's root store.</p>"
        "<p>Each page is drawn by its own isolated process, with no files or network.</p>"
        "<p><strong>KOs Browser 0.1</strong> is a first release, for reading. It shows a page's text, "
        "links and forms, its own style sheets (colors, fonts, spacing and borders) and its scripts. "
        "Not yet: images from the web, linked style sheets, flex and grid layout, cookies, "
        "logins, and forms sent over the network.</p>"
        "<p>A page it cannot read says why on the status line.</p>"
        "<p><a href=javascript>How pages run JavaScript</a></p>"
        "<p><a href=guide>Return to the guide</a></p>"
        "<p><a href=home>Return to the start page</a></p></section>"),
    /* #162: the scripts check the language and the page's limits; the status
       line reports how they ended (kernel/docs/browser-js.md) */
    PAGE("javascript", "JavaScript",
        "<section class=card><h1>JavaScript</h1>"
        "<p>Pages run their scripts in their own renderer, after the page shows: inline ones, "
        "and on web pages those of the page's own site (src=), in document order.</p>"
        "<p>Scripts get the language (ECMAScript, by QuickJS) and the page: document, its elements, "
        "events, timers and microtasks. fetch() reads with GET from the page's own site only; "
        "built-in pages fetch nothing. Scripts cannot store anything.</p>"
        "<p>All the scripts of a page share 2 seconds, 6 MiB of memory and 1 MiB of stack; "
        "each event or timer then gets 1 second. Past them the scripts stop and the page stays.</p>"
        "<p>The status line says how the scripts ended. This page checks the language.</p>"
        "<p><a href=javascript-dom>A page its scripts change</a></p>"
        "<p><a href=javascript-loop>A script that never ends</a></p>"
        "<p><a href=javascript-memory>A script that fills its memory</a></p>"
        "<p><a href=javascript-error>A script with an error</a></p>"
        "<p><a href=about>About the browser</a></p></section>"
        "<script>(function () {\n"
        "  function check(ok, what) { if (!ok) throw new Error('language check failed: ' + what); }\n"
        "  check([1, 2, 3].map(x => x * 2).join() === '2,4,6', 'arrow functions');\n"
        "  class A { #x = 1; get x() { return this.#x; } static s() { return 's'; } }\n"
        "  check(new A().x === 1 && A.s() === 's', 'classes');\n"
        "  function* g() { yield 1; yield 2; }\n"
        "  check([...g()].join() === '1,2', 'generators');\n"
        "  const { a, ...rest } = { a: 1, b: 2, c: 3 };\n"
        "  check(a === 1 && Object.keys(rest).join() === 'b,c', 'destructuring');\n"
        "  check(JSON.stringify(JSON.parse('{\\\"k\\\":[1,\\\"x\\\",null]}')) === '{\\\"k\\\":[1,\\\"x\\\",null]}', 'JSON');\n"
        "  check(/(\\d+)-(?<m>\\d+)/.exec('2026-12').groups.m === '12', 'regular expressions');\n"
        "  check(10n ** 20n === 100000000000000000000n, 'BigInt');\n"
        "  check(Math.hypot(3, 4) === 5 && Math.cbrt(27) === 3 && Math.sqrt(2) === 1.4142135623730951 &&\n"
        "        Math.sin(Math.PI / 2) === 1 && Math.exp(1) === Math.E, 'Math');\n"
        "  check((0.1 + 0.2).toFixed(2) === '0.30' && (123.456).toPrecision(4) === '123.5' &&\n"
        "        0.1 + 0.2 === 0.30000000000000004 && String(1e21) === '1e+21', 'numbers');\n"
        "  check(new Map([[1, 'a']]).get(1) === 'a' && new Set([1, 1, 2]).size === 2, 'collections');\n"
        "  check(new Uint8Array([1, 2, 300])[2] === 44, 'typed arrays');\n"
        "  check(String.fromCodePoint(0x1F600).length === 2 && '\\u00e9'.normalize('NFD').length === 2, 'Unicode');\n"
        "  check(new Date(Date.UTC(2026, 11, 26)).toISOString() === '2026-12-26T00:00:00.000Z', 'Date');\n"
        "  check(new Proxy({}, { get: (t, k) => k }).hi === 'hi', 'Proxy');\n"
        "  check(typeof document === 'object' && window === globalThis && typeof setTimeout === 'function', 'the page');\n"
        "  check(typeof fetch === 'function' && typeof AbortController === 'function', 'fetch');\n"
        "  check(typeof XMLHttpRequest === 'undefined' && typeof localStorage === 'undefined' &&\n"
        "        typeof std === 'undefined' && typeof os === 'undefined', 'no other network, storage or system APIs');\n"
        "})();</script>"),
    /* #167: the page's DOM, events, timers and a local form; without its
       script it still reads and its links work (kernel/docs/browser-js.md) */
    PAGE("javascript-dom", "A page its scripts change",
        "<section class=card id=card><h1>A page its scripts change</h1>"
        "<p id=status>Its script has not run: the page reads and its links work without it.</p>"
        "<p><button id=count>Clicked 0 times</button> <button id=colours>Change colours</button></p>"
        "<p id=clock>Timer: not started</p>"
        "<p id=keys>Keys: click here, then press one</p>"
        "<form id=hello><p>Name: <input id=name placeholder='Type a name'> <button id=greet>Say hello</button></p></form>"
        "<p id=greeting>Nobody greeted yet. The form is never sent.</p>"
        "<p id=order>Order: not known</p>"
        "<p id=fetch>Fetch: not tried</p>"
        "<p><a href=javascript>Back to JavaScript</a></p></section>"
        "<script>(function () {\n"
        "  const $ = id => document.getElementById(id);\n"
        "  const order = [];\n"
        "  let clicks = 0, ticks = 0;\n"
        "  $('count').addEventListener('click', () => {\n"
        "    clicks += 1;\n"
        "    $('count').textContent = 'Clicked ' + clicks + (clicks === 1 ? ' time' : ' times');\n"
        "  });\n"
        "  $('colours').addEventListener('click', () => {\n"
        "    $('card').classList.toggle('alt');\n"
        "    $('status').classList.toggle('note');\n"
        "  });\n"
        "  const timer = setInterval(() => {\n"
        "    ticks += 1;\n"
        "    $('clock').textContent = 'Timer: ' + ticks + ' s';\n"
        "    if (ticks === 3600) clearInterval(timer);\n"
        "  }, 1000);\n"
        "  document.addEventListener('keydown', e => {\n"
        "    if (e.target.tagName !== 'INPUT') $('keys').textContent = 'Keys: ' + (e.key === ' ' ? 'Space' : e.key);\n"
        "  });\n"
        "  $('hello').addEventListener('submit', e => {\n"
        "    e.preventDefault();\n"
        "    const name = $('name').value.trim();\n"
        "    $('greeting').textContent = name ? 'Hola, ' + name + '!' : 'Type a name first';\n"
        "  });\n"
        "  setTimeout(() => order.push('timer'), 0);\n"
        "  Promise.resolve().then(() => order.push('microtask'));\n"
        "  document.addEventListener('DOMContentLoaded', () => {\n"
        "    order.push('DOMContentLoaded');\n"
        "    $('status').textContent = 'Its script ran: the page answers clicks, keys and timers.';\n"
        "  });\n"
        "  setTimeout(() => { $('order').textContent = 'Order: ' + order.join(', '); }, 20);\n"
        "  order.push('script');\n"
        "  fetch('home').then(() => { $('fetch').textContent = 'Fetch: answered'; },\n"
        "    e => { $('fetch').textContent = 'Fetch: refused, ' + e.message.replace('fetch: ', ''); });\n"
        "})();</script>"),
    PAGE("javascript-loop", "A script that never ends",
        "<section class=card><h1>A script that never ends</h1>"
        "<p>Its loop stops at the page's 2 seconds. The page stays, and the browser answers all along.</p>"
        "<p><a href=javascript>Back to JavaScript</a></p></section>"
        "<script>for (;;) {}</script>"),
    PAGE("javascript-memory", "A script that fills its memory",
        "<section class=card><h1>A script that fills its memory</h1>"
        "<p>It stops at the page's 6 MiB. Nothing else in KOs loses memory.</p>"
        "<p><a href=javascript>Back to JavaScript</a></p></section>"
        "<script>var keep = []; for (;;) keep.push(new Array(4096).fill(keep.length));</script>"),
    PAGE("javascript-error", "A script with an error",
        "<section class=card><h1>A script with an error</h1>"
        "<p>The first script throws; the second still runs.</p>"
        "<p><a href=javascript>Back to JavaScript</a></p></section>"
        "<script>var answer = 42;\nanswer.toUpperCase();</script>"
        "<script>var after = answer + 1;</script>"),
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
    "a{color:#a2c8ff;font-size:16px}"
    ".card.alt{background-color:#3a2c4f;border-color:#b58cd9}.note{color:#ffd37a}";
/* Web pages: black on white, as the web expects, then their own <style>
   sheets (#174, web_page_css.h) and inline style attributes */
static const char web_author[] =
    "body{color:#111111;margin:4px}a{color:#1a4fd6}h1{margin:4px}h2{margin:3px}p{margin:3px}"
    "li{margin:1px}pre{color:#202020}";

static struct web_dom dom;
static struct web_css css;
static char page_css[WEB_CSS_BYTES];       /* web_author and the page's sheets */
static uint32_t page_css_len;              /* 0: none of its own */
static struct web_layout layout;
static unsigned char raw[KOS_WEB_DOC_MAX];  /* the document as the browser sent it */
static uint32_t raw_len;
static char doc[WEB_DOM_INPUT_MAX];         /* as UTF-8 */
static uint32_t doc_len;
static uint32_t pixels[KOS_WEB_FRAME_MAX_W * KOS_WEB_FRAME_MAX_H];
static union { kos_web_ipc_header_t h; unsigned char bytes[KOS_WEB_IPC_MESSAGE]; } in;
static struct { kos_web_ipc_header_t h; kos_web_state_t s; } out_state;
static struct { kos_web_ipc_header_t h; char href[KOS_WEB_URL_MAX]; } out_link;

static struct webjs_page js;

static struct {
    kos_web_load_t load;
    int loaded, built, web, cut, status;
    int scripts_due;               /* run the page's scripts once its first frame is out */
    int w, h, focused, scroll, focus, left;
    uint32_t input_seq, frame_seq;
    int answer;                    /* a VIEW, INPUT or END wants a frame and a state */
    char title[96];
} r;

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}

/* ------------------------------------------------------------------ build */

static int displayed_link(int node) {
    return node > 1 && node <= (int)dom.count && dom.nodes[node].kind == DOM_A && dom.nodes[node].href &&
           web_layout_anchor_y(&layout, (uint16_t)node) >= 0;
}
/* What Tab and clicks focus: shown links and form controls (#167) */
static int control(int node) {
    if (node <= 1 || node > (int)dom.count) return 0;
    const struct web_dom_node *n = &dom.nodes[node];
    if (n->kind == DOM_BUTTON) return 1;
    if (n->kind != DOM_INPUT) return 0;
    const char *t = n->type ? dom.strings + n->type : "";
    return strcmp(t, "hidden") != 0;
}
static int focusable(int node) {
    return displayed_link(node) || (control(node) && web_layout_node_y(&layout, (uint16_t)node) >= 0);
}
static int view_width(void) { return r.w < WEB_LAYOUT_MAX_WIDTH ? r.w : WEB_LAYOUT_MAX_WIDTH; }
static int layout_page(void) {
    return web_layout_build_media(&dom, &css, view_width(), &layout, web_asset_local, (void *)r.load.url) == WEB_LAYOUT_OK;
}
static void scroll_to(int n) { r.scroll = web_layout_scroll(&layout, r.h, n); }

static int compute_style(void) {
    const struct web_css_input ua = {web_css_browser_defaults, web_css_browser_defaults_length};
    const struct web_css_input sheet = r.web ? (struct web_css_input){web_author, sizeof(web_author) - 1u}
                                             : (struct web_css_input){author, sizeof(author) - 1u};
    /* A page's own sheets past the cascade's budgets: without them */
    if (r.web && page_css_len &&
        web_css_compute(&dom, ua, (struct web_css_input){page_css, page_css_len}, &css) == WEB_CSS_OK)
        return 1;
    if (web_css_compute(&dom, ua, sheet, &css) == WEB_CSS_OK) return 1;
    if (!r.web) return 0;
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
        if (!r.web || n < 64) break;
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
        for (; *s && n + 1 < sizeof r.title; ++s) {
            const unsigned c = (unsigned char)*s;
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                if (!space) r.title[n++] = ' ';
                space = 1;
            } else if (c < 0x80) { r.title[n++] = (char)c; space = 0; }
            else if (c >= 0xc0) { r.title[n++] = '?'; space = 0; }   /* one mark per character */
        }
        while (n && r.title[n - 1] == ' ') --n;
        r.title[n] = 0;
        if (n) return;
        break;
    }
}

/* The page's bytes as UTF-8 in doc: a declared Latin-1 charset is
   converted, and so is any byte that is not UTF-8. NUL is dropped.
   1 when the page did not fit and was cut. */
static int decode(const unsigned char *src, size_t n, int latin1) {
    uint32_t o = 0;
    size_t i = 0;
    doc_len = 0;
    while (i < n) {
        uint32_t scalar = 0;
        int32_t k = src[i] < 0x80 ? 1 : latin1 ? 0 : kos_web_utf8(src + i, (uint32_t)(n - i > 4 ? 4 : n - i), &scalar);
        if (k > 0 && src[i] >= 0x80 && !scalar) k = 0;
        if (k <= 0) {                             /* one Latin-1 byte, as two UTF-8 bytes */
            const unsigned c = src[i] >= 0xa0 ? src[i] : '?';
            if (o + 2 > sizeof doc) { doc_len = o; return 1; }
            if (c < 0x80) doc[o++] = (char)c;
            else { doc[o++] = (char)(0xc0 | c >> 6); doc[o++] = (char)(0x80 | (c & 0x3f)); }
            ++i;
            continue;
        }
        if (o + (uint32_t)k > sizeof doc) { doc_len = o; return 1; }
        if (src[i]) { memcpy(doc + o, src + i, (size_t)k); o += (uint32_t)k; }   /* NUL dropped */
        i += (size_t)k;
    }
    doc_len = o;
    return 0;
}
/* Plain text, shown preformatted */
static int decode_text(const unsigned char *src, size_t n) {
    static const char open[] = "<pre>";
    uint32_t o = sizeof open - 1;
    memcpy(doc, open, o);
    for (size_t i = 0; i < n; ++i) {
        const char *e = src[i] == '<' ? "&lt;" : src[i] == '&' ? "&amp;" : 0;
        if (!src[i]) continue;
        const uint32_t len = e ? (uint32_t)strlen(e) : 1u;
        if (o + len > sizeof doc) { doc_len = o; return 1; }
        if (e) memcpy(doc + o, e, len);
        else doc[o] = (char)(src[i] < 0x80 ? src[i] : '?');   /* the 8x8 font is ASCII */
        o += len;
    }
    doc_len = o;
    return 0;
}

/* The scripts run from the document as it came (raw, not the ASCII copy):
   the built-in pages' and web pages' (#172), whose external scripts and
   fetches the browser loads from the page's own origin */
static const char *script_source;
static void find_scripts(const char *html, uint32_t n) {
    webjs_scan(&js, html, n);
    script_source = html;
    r.scripts_due = js.count > 0;
    if (r.scripts_due) js.result = KOS_WEB_SCRIPT_PENDING;
}

/* ------------------------------------------------------------- requests */

/* FETCH and CANCEL messages not sent yet; the channel takes two at a time */
enum { REQUESTS_OUT = 48 };
static struct { kos_web_ipc_header_t h; kos_web_fetch_t f; } out_fetch;
struct request { uint32_t type; kos_web_fetch_t f; };
static struct request requests[REQUESTS_OUT];
static unsigned requests_head, requests_count;
#define SCRIPT_ID 0x80000000u            /* | the script's index: a <script src> */

static int request(uint32_t type, uint32_t id, uint32_t kind, const char *url, uint32_t length) {
    if (requests_count == REQUESTS_OUT || length >= KOS_WEB_URL_MAX) return 0;
    struct request *q = &requests[(requests_head + requests_count++) % REQUESTS_OUT];
    memset(q, 0, sizeof *q);
    q->type = type;
    q->f.id = id;
    q->f.kind = kind;
    if (length) memcpy(q->f.url, url, length);
    return 1;
}
static void send_requests(void) {
    while (requests_count) {
        const unsigned i = requests_head;
        uint32_t n = sizeof out_fetch.f;
        if (requests[i].type == KOS_WEB_MSG_CANCEL) n = sizeof(uint32_t);
        out_fetch.h = (kos_web_ipc_header_t){KOS_WEB_IPC_VERSION, requests[i].type, 0, n};
        memcpy(&out_fetch.f, &requests[i].f, sizeof out_fetch.f);
        if (call(KOS_SC_WEB_IPC_SEND, (uint32_t)(uintptr_t)&out_fetch, (uint32_t)sizeof out_fetch.h + n, 0) ==
            KOS_SC_E_AGAIN) return;
        requests_head = (requests_head + 1) % REQUESTS_OUT;
        --requests_count;
    }
}

/* fetch() and AbortController, from the page's scripts (js_dom.h) */
static void page_fetch(void *ctx, uint32_t id, const char *url, uint32_t length) {
    (void)ctx;
    if (!url) { request(KOS_WEB_MSG_CANCEL, id, 0, 0, 0); return; }
    request(KOS_WEB_MSG_FETCH, id, KOS_WEB_FETCH_DATA, url, length);
}

/* The external script whose turn it is: its src, its HTML character
   references decoded (the common ones) */
static void request_script(void) {
    if (!js.waiting || js.next >= js.count) return;
    const char *s = script_source + js.script[js.next].offset;
    const uint32_t n = js.script[js.next].length;
    char url[KOS_WEB_URL_MAX];
    uint32_t o = 0;
    static const struct { const char *name; char c; } refs[] = {
        {"&amp;", '&'}, {"&quot;", '"'}, {"&#39;", '\''}, {"&apos;", '\''}, {"&lt;", '<'}, {"&gt;", '>'}};
    for (uint32_t i = 0; i < n && o + 1 < sizeof url;) {
        unsigned k = 0, len = 0;
        if (s[i] == '&')
            for (; k < sizeof refs / sizeof *refs; ++k) {
                len = (unsigned)strlen(refs[k].name);
                if (i + len <= n && !memcmp(s + i, refs[k].name, len)) break;
            }
        if (s[i] == '&' && k < sizeof refs / sizeof *refs) { url[o++] = refs[k].c; i += len; }
        else url[o++] = s[i++];
    }
    /* The queue holds the page's 16 fetches, their cancels and this one */
    request(KOS_WEB_MSG_FETCH, SCRIPT_ID | js.next, KOS_WEB_FETCH_SCRIPT, url, o);
}

/* The response streaming in: one at a time, in the order they were asked */
static unsigned char fetched[KOS_WEB_FETCH_MAX];
static struct { int active; kos_web_reply_t reply; uint32_t received; } stream;

static void send_navigation(const char *href);

/* After a script task (#167): its tree restyled and laid out again, the
   focus it asked for, the address it went to */
static void apply_js(void) {
    if (js.rebuilt) {
        if (js.rebuilt == 2) r.cut = 1;
        if (!compute_style() || !layout_page()) r.status = KOS_WEB_STATE_LAYOUT_BUDGET;
        else {
            title_from_dom();
            scroll_to(r.scroll);
        }
        r.answer = 1;
    }
    if (js.focus >= 0) {
        r.focus = focusable(js.focus) ? js.focus : 0;
        if (r.focus) r.left = 0;
        r.answer = 1;
    }
    if (r.focus && !focusable(r.focus)) r.focus = 0;
    webjs_focus((uint32_t)r.focus);
    if (js.navigation[0]) send_navigation(js.navigation);
}

static void run_scripts(void) {
    r.scripts_due = 0;
    webjs_view(view_width(), r.h);
    webjs_focus((uint32_t)r.focus);
    js_dom_set_fetch(page_fetch, 0);
    /* doc holds a web page's UTF-8 copy; a built-in page's scripts use it for
       their DOM's records */
    if (webjs_start(&js, script_source, r.web && r.load.charset == KOS_WEB_CHARSET_LATIN1, r.load.utc_ms,
                    kos_uptime_ms, &dom, r.load.url, doc, sizeof doc))
        request_script();
    apply_js();
}

/* A response came in whole, or failed: to the script waiting for it, or to
   the fetch() that asked */
static void complete(const kos_web_reply_t *reply, const unsigned char *body, uint32_t length) {
    webjs_view(view_width(), r.h);
    webjs_focus((uint32_t)r.focus);
    const int ok = reply->result == KOS_WEB_REPLY_OK;
    if (reply->id & SCRIPT_ID) {
        if (!js.waiting || (reply->id & ~SCRIPT_ID) != js.next) return;
        const int good = ok && reply->status >= 200 && reply->status < 300;
        if (webjs_external(&js, good ? (const char *)body : 0, good ? length : 0,
                           reply->charset == KOS_WEB_CHARSET_LATIN1))
            request_script();
    } else {
        static const char *const why[] = {"", "blocked: not the page's origin", "the request failed",
                                          "the response is larger than 256 KiB", "cancelled", "too many requests"};
        char failure[160];
        if (!ok) {
            const char *base = reply->result < sizeof why / sizeof *why ? why[reply->result] : "the request failed";
            if (reply->error[0]) snprintf(failure, sizeof failure, "%s (%s)", base, reply->error);
            else snprintf(failure, sizeof failure, "%s", base);
        }
        const struct js_dom_response response = {ok ? 0 : failure, reply->status, reply->redirected != 0,
                                                 reply->charset == KOS_WEB_CHARSET_LATIN1, reply->url, reply->mime,
                                                 (const char *)body, length};
        if (!webjs_fetched(&js, reply->id, &response)) return;
    }
    apply_js();
    r.answer = 1;
}

static int reply(const unsigned char *p) {
    if (stream.active) return 0;                       /* the previous body has not ended */
    memcpy(&stream.reply, p, sizeof stream.reply);
    kos_web_reply_t *q = &stream.reply;
    q->mime[sizeof q->mime - 1] = 0;
    q->url[sizeof q->url - 1] = 0;
    q->error[sizeof q->error - 1] = 0;
    if (q->result == KOS_WEB_REPLY_OK && q->total > KOS_WEB_FETCH_MAX) return 0;
    if (q->result != KOS_WEB_REPLY_OK || !q->total) { complete(q, fetched, 0); return 1; }
    stream.active = 1;
    stream.received = 0;
    return 1;
}

static int body_part(const unsigned char *p, uint32_t n) {
    uint32_t id;
    memcpy(&id, p, sizeof id);
    n -= (uint32_t)sizeof id;
    if (!stream.active || id != stream.reply.id || n > stream.reply.total - stream.received) return 0;
    memcpy(fetched + stream.received, p + sizeof id, n);
    if ((stream.received += n) == stream.reply.total) {
        stream.active = 0;
        complete(&stream.reply, fetched, stream.received);
    }
    return 1;
}

static void build_document(void) {
    r.built = 1;
    r.status = KOS_WEB_STATE_OK;
    r.title[0] = 0;
    r.scroll = r.focus = 0;
    if (r.load.kind == KOS_WEB_DOC_BUILTIN) {
        const struct Page *p = 0;
        for (unsigned i = 0; i < sizeof(pages) / sizeof(*pages); ++i)
            if (!strcmp(r.load.url, pages[i].url)) p = &pages[i];
        if (!p) { r.status = KOS_WEB_STATE_NOT_FOUND; return; }
        memcpy(r.title, p->title, strlen(p->title) + 1);
        if (!build(p->html, (uint32_t)p->length)) r.status = KOS_WEB_STATE_DOC_BUDGET;
        else find_scripts(p->html, (uint32_t)p->length);
        return;
    }
    r.web = 1;
    page_css_len = 0;
    r.cut = (r.load.kind == KOS_WEB_DOC_TEXT ? decode_text(raw, raw_len)
                                              : decode(raw, raw_len, r.load.charset == KOS_WEB_CHARSET_LATIN1)) ||
            r.load.cut || raw_len < r.load.total;
    /* The browser's own sheet takes some of the cascade's rule blocks */
    if (r.load.kind == KOS_WEB_DOC_HTML)
        page_css_len = web_page_css(doc, doc_len, web_author, sizeof(web_author) - 1u,
                                    WEB_CSS_RULES - 16u, page_css, sizeof page_css);
    if (page_css_len == sizeof(web_author)) page_css_len = 0;   /* web_author alone */
    const int built = build(doc, doc_len);
    if (!built) r.status = KOS_WEB_STATE_DOC_BUDGET;
    else {
        if (built == 2) r.cut = 1;
        title_from_dom();
        if (r.load.kind == KOS_WEB_DOC_HTML) find_scripts((const char *)raw, raw_len);
    }
}

/* ------------------------------------------------------------------ input */

static void reveal(int node) {
    const int y = displayed_link(node) ? web_layout_anchor_y(&layout, (uint16_t)node)
                                       : web_layout_node_y(&layout, (uint16_t)node);
    if (y < r.scroll || y + 20 > r.scroll + r.h) scroll_to(y);
}

static void tab(int back, int enter) {
    const int last = (int)dom.count;
    int f = enter ? (back ? last + 1 : 1) : r.focus;
    r.left = 0;
    do f += back ? -1 : 1;
    while (f >= 2 && f <= last && !focusable(f));
    if (f < 2 || f > last) { r.focus = 0; r.left = 1; return; }
    r.focus = f;
    reveal(f);
}

static void navigate(int node) {
    if (!displayed_link(node)) return;
    send_navigation(dom.strings + dom.nodes[node].href);
}

static void send_navigation(const char *href) {
    const size_t n = strlen(href);
    if (!n || n >= sizeof out_link.href) return;
    out_link.h = (kos_web_ipc_header_t){KOS_WEB_IPC_VERSION, KOS_WEB_MSG_NAVIGATE, 0, (uint32_t)n};
    memcpy(out_link.href, href, n);
    /* At most two in flight: wait for the browser to take one */
    for (unsigned i = 0; i < 400; ++i) {
        const int32_t e = call(KOS_SC_WEB_IPC_SEND, (uint32_t)(uintptr_t)&out_link,
                               (uint32_t)(sizeof out_link.h + n), 0);
        if (e != KOS_SC_E_AGAIN) return;
        call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
}

/* The DOM's name of a key (#167): "a", "Enter", "ArrowUp"; "" for none */
static void key_name(uint32_t code, uint32_t ch, char out[8]) {
    static const struct { uint32_t code; const char *name; } named[] = {
        {KOS_GFX_KEY_ENTER, "Enter"}, {KOS_GFX_KEY_BACKSPACE, "Backspace"}, {KOS_GFX_KEY_DELETE, "Delete"},
        {KOS_GFX_KEY_UP, "ArrowUp"}, {KOS_GFX_KEY_DOWN, "ArrowDown"}, {KOS_GFX_KEY_LEFT, "ArrowLeft"},
        {KOS_GFX_KEY_RIGHT, "ArrowRight"}, {KOS_GFX_KEY_HOME, "Home"}, {KOS_GFX_KEY_END, "End"},
        {KOS_GFX_KEY_SPACE, " "}, {KOS_GFX_KEY_INSERT, "Insert"},
    };
    out[0] = 0;
    for (unsigned i = 0; i < sizeof named / sizeof *named; ++i)
        if (named[i].code == code) { memcpy(out, named[i].name, strlen(named[i].name) + 1); return; }
    if (ch >= 32 && ch < 127) { out[0] = (char)ch; out[1] = 0; }
    else if (ch >= 160 && ch < 256) {             /* Latin-1, as UTF-8 */
        out[0] = (char)(0xc0 | ch >> 6); out[1] = (char)(0x80 | (ch & 0x3f)); out[2] = 0;
    }
}

/* What a click does: the page's listeners first, then the link or the
   control under it, unless one prevented it */
static void click(int x, int y) {
    const struct web_viewport port = {0, 0, view_width(), r.h};
    const uint16_t link = web_layout_hit(&layout, port, r.scroll, x, y);
    const uint16_t node = web_layout_hit_node(&layout, port, r.scroll, x, y);
    char href[KOS_WEB_URL_MAX] = "";
    if (link && displayed_link(link)) {
        const char *h = dom.strings + dom.nodes[link].href;
        if (strlen(h) < sizeof href) memcpy(href, h, strlen(h) + 1);
    }
    if (js.live) {
        const int flags = webjs_click(&js, node, x, y);
        apply_js();
        if (flags & JS_DOM_PREVENTED) return;
        if (href[0]) send_navigation(href);
        return;
    }
    if (link) { r.focus = link; navigate(link); }
    else if (control(node)) r.focus = node;
}

static void key(uint32_t code, uint32_t ch, uint32_t mods) {
    char name[8];
    key_name(code, ch, name);
    const int focus = focusable(r.focus) ? r.focus : 0;
    char href[KOS_WEB_URL_MAX] = "";
    if (displayed_link(focus)) {
        const char *h = dom.strings + dom.nodes[focus].href;
        if (strlen(h) < sizeof href) memcpy(href, h, strlen(h) + 1);
    }
    if (js.live && name[0]) {
        const unsigned m = (mods & 1u ? JS_DOM_SHIFT : 0u) | (mods & 2u ? JS_DOM_CTRL : 0u) | (mods & 4u ? JS_DOM_ALT : 0u);
        const int flags = webjs_key(&js, (uint32_t)focus, name, m);
        apply_js();
        if (flags & (JS_DOM_PREVENTED | JS_DOM_TEXT)) return;
    }
    /* The defaults: Enter and Space follow the focused link; the arrows scroll */
    if ((code == KOS_GFX_KEY_ENTER || code == KOS_GFX_KEY_SPACE) && href[0]) send_navigation(href);
    else if (code == KOS_GFX_KEY_UP) scroll_to(r.scroll - 20);
    else if (code == KOS_GFX_KEY_DOWN) scroll_to(r.scroll + 20);
    else if (code == KOS_GFX_KEY_HOME) scroll_to(0);
    else if (code == KOS_GFX_KEY_END) scroll_to(WEB_LAYOUT_MAX_HEIGHT);
}

static void input(const kos_web_input_t *e) {
    r.input_seq = e->seq;
    r.left = 0;
    if (!r.built || r.status != KOS_WEB_STATE_OK) return;
    switch (e->kind) {
    case KOS_WEB_INPUT_SCROLL_TO: scroll_to(e->a); break;
    case KOS_WEB_INPUT_SCROLL_BY: scroll_to(r.scroll + e->a); break;
    case KOS_WEB_INPUT_SCROLL_END: scroll_to(WEB_LAYOUT_MAX_HEIGHT); break;
    case KOS_WEB_INPUT_TAB: tab(e->a != 0, e->b != 0); webjs_focus((uint32_t)r.focus); break;
    case KOS_WEB_INPUT_CLICK: click(e->a, e->b); break;
    case KOS_WEB_INPUT_ACTIVATE: navigate(r.focus); break;
    case KOS_WEB_INPUT_FOCUS_TOP: r.focus = 0; webjs_focus(0); break;
    case KOS_WEB_INPUT_KEY: key((uint32_t)e->a, (uint32_t)e->b & 0xffffu, (uint32_t)e->b >> 16); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ output */

static void paint(void) {
    const uint32_t bg = r.web ? PAPER : BACKGROUND;
    const int w = r.w, h = r.h;
    for (int i = 0; i < w * h; ++i) pixels[i] = bg;
    if (!r.built || r.status != KOS_WEB_STATE_OK) return;
    const struct web_viewport port = {0, 0, view_width(), h};
    (void)web_layout_paint(&layout, port, r.scroll,
        r.focused && focusable(r.focus) ? (uint16_t)r.focus : 0,
        (struct web_surface){pixels, w, h}, font);
}

/* Paint, hand over the frame, then the state that it shows. 1 done, 0 the
   browser has not taken the previous frame yet (try again later). */
static int state_owed;              /* a frame went out; its state has not yet */
static void send_state(void) {
    if (call(KOS_SC_WEB_IPC_SEND, (uint32_t)(uintptr_t)&out_state, sizeof out_state, 0) != KOS_SC_E_AGAIN)
        state_owed = 0;
}

static int answer(void) {
    if (r.w < 1 || r.h < 1) return 1;
    paint();
    const int32_t e = call(KOS_SC_WEB_IPC_FRAME, (uint32_t)(uintptr_t)pixels,
                           (uint32_t)r.w << 16 | (uint32_t)r.h, r.frame_seq + 1);
    if (e == KOS_SC_E_AGAIN) return 0;
    if (e == KOS_SC_OK) ++r.frame_seq;
    kos_web_state_t *s = &out_state.s;
    out_state.h = (kos_web_ipc_header_t){KOS_WEB_IPC_VERSION, KOS_WEB_MSG_STATE, 0, sizeof *s};
    s->status = r.built ? (uint32_t)r.status : KOS_WEB_STATE_LOADING;
    s->cut = (uint32_t)r.cut;
    s->input_seq = r.input_seq;
    s->focus = (uint32_t)r.focus;
    s->left_page = (uint32_t)r.left;
    s->scroll = r.scroll;
    s->max_scroll = r.built && r.status == KOS_WEB_STATE_OK ? web_layout_scroll(&layout, r.h, WEB_LAYOUT_MAX_HEIGHT) : 0;
    s->frame_seq = r.frame_seq;
    memcpy(s->title, r.title, sizeof s->title);
    s->title[sizeof s->title - 1] = 0;
    s->scripts = js.found;
    s->scripts_ran = js.ran;
    s->scripts_skipped = js.skipped;
    /* Still loading an external script: pending, whatever ran before it */
    s->script_result = js.waiting && js.result == KOS_WEB_SCRIPT_NONE ? KOS_WEB_SCRIPT_PENDING : js.result;
    memcpy(s->script_message, js.message, sizeof s->script_message);
    s->script_message[sizeof s->script_message - 1] = 0;
    /* The channel may be full (requests share it): the state is owed, and
       no new frame goes out before it, since the browser takes a frame only
       with its state */
    state_owed = 1;
    send_state();
    return 1;
}

/* ------------------------------------------------------------------ main */

static int handle(void) {
    const uint32_t n = in.h.length;
    const unsigned char *p = in.bytes + sizeof in.h;
    switch (in.h.type) {
    case KOS_WEB_MSG_LOAD:
        if (r.loaded || n != sizeof r.load) return 0;
        memcpy(&r.load, p, sizeof r.load);
        r.load.url[sizeof r.load.url - 1] = 0;
        if (r.load.total > KOS_WEB_DOC_MAX) return 0;
        r.loaded = 1;
        return 1;
    case KOS_WEB_MSG_DATA:
        if (!r.loaded || r.built || n > sizeof raw - raw_len) return 0;
        memcpy(raw + raw_len, p, n);
        raw_len += n;
        return 1;
    case KOS_WEB_MSG_END:
        if (!r.loaded || r.built) return 0;
        build_document();
        r.answer = 1;
        return 1;
    case KOS_WEB_MSG_VIEW: {
        kos_web_view_t v;
        memcpy(&v, p, sizeof v);
        if (v.width < 1 || v.height < 1 || v.width > (int)KOS_WEB_FRAME_MAX_W || v.height > (int)KOS_WEB_FRAME_MAX_H)
            return 0;
        const int reflow = r.built && r.status == KOS_WEB_STATE_OK && view_width() != (v.width < WEB_LAYOUT_MAX_WIDTH ? v.width : WEB_LAYOUT_MAX_WIDTH);
        r.w = v.width; r.h = v.height; r.focused = v.focused != 0;
        webjs_view(view_width(), r.h);
        if (reflow && !layout_page()) r.status = KOS_WEB_STATE_LAYOUT_BUDGET;
        if (r.built && r.status == KOS_WEB_STATE_OK) scroll_to(r.scroll);
        r.answer = r.built;
        return 1;
    }
    case KOS_WEB_MSG_REPLY: return r.built && reply(p);
    case KOS_WEB_MSG_BODY: return r.built && body_part(p, n);
    case KOS_WEB_MSG_INPUT: {
        kos_web_input_t e;
        memcpy(&e, p, sizeof e);
        input(&e);
        r.answer = r.built;
        return 1;
    }
    default: return 0;
    }
}

/* Before reading anything, check the confinement it relies on: every one of
   these must be refused before dispatch (kos_web_renderer_allows). A
   renderer that could open a file, a socket or a window draws nothing. */
static int confined(void) {
    static const uint32_t denied[] = {
        KOS_SC_FILE_OPEN, KOS_SC_FILE_READ, KOS_SC_FILE_WRITE, KOS_SC_FILE_LIST, KOS_SC_GFX_OPEN,
        KOS_SC_GFX_PRESENT, KOS_SC_CONSOLE_WRITE, KOS_SC_CONSOLE_READ, KOS_SC_DNS_START,
        KOS_SC_TCP_CONNECT_IPV4, KOS_SC_TCP_LISTEN_IPV4, KOS_SC_ENTROPY, KOS_SC_TRUSTED_UTC,
        KOS_SC_PROCESS_LIST, KOS_SC_PROCESS_CONTROL, KOS_SC_EXEC_REQUEST, KOS_SC_NET_INFO,
        KOS_SC_CURSOR_CONTROL, KOS_SC_MOUSE_INFO, KOS_SC_MOUSE_CALIBRATE,
        KOS_SC_AUDIO_DEVICE_INFO, KOS_SC_PIPE_CATALOG, KOS_SC_MQ_CATALOG, KOS_SC_MQ_SEND, KOS_SC_MQ_RECEIVE, KOS_SC_SELF_IDENTITY, KOS_SC_ACCOUNT_ADMIN, KOS_SC_SCHED_STATS, KOS_SC_WEB_IPC_OPEN, 65535u
    };
    for (unsigned i = 0; i < sizeof denied / sizeof *denied; ++i)
        if (call(denied[i], 0, 0, 0) != KOS_SC_E_ACCESS) return 0;
    return 1;
}

/* QuickJS gave up (a failed assertion): end the page, not the browser */
static void js_fatal(const char *why) {
    (void)why;
    for (;;) call(KOS_SC_EXIT, 5, 0, 0);
}

int kos_demo_main(void) {
    unsigned idle = 0;
    if (!confined()) return 4;
    kos_js_set_fatal(js_fatal);
    for (;;) {
        const int32_t got = call(KOS_SC_WEB_IPC_RECV, (uint32_t)(uintptr_t)&in, sizeof in, 0);
        if (got > 0) {
            /* A browser that breaks the protocol gets no page */
            if ((uint32_t)got < sizeof in.h || !handle()) return 2;
            idle = 0;
            continue;                      /* drain the queue before painting */
        }
        if (got == KOS_SC_E_CANCELLED) return 0;   /* a newer document replaced this one */
        if (got != KOS_SC_E_AGAIN) return 3;
        send_requests();
        if (state_owed) send_state();
        else if (r.answer && answer()) r.answer = 0;
        /* The scripts run once the page shows; their result goes out with a new state */
        if (!r.answer && r.scripts_due) {
            run_scripts();
            r.answer = 1;
            continue;
        }
        /* The page's timers (#167), between messages */
        if (!r.answer && js.live && js.next_timer >= 0 && (int64_t)kos_uptime_ms() >= js.next_timer) {
            const uint32_t before = js.result;
            if (webjs_timers(&js)) {
                apply_js();
                if (js.result != before || !js.live) r.answer = 1;
            }
            idle = 0;
            continue;
        }
        /* Right after a message more usually follow: yield before sleeping */
        if (++idle < 64) call(KOS_SC_YIELD, 0, 0, 0);
        else call(KOS_SC_SLEEP_TICKS, 1, 0, 0);
    }
}
