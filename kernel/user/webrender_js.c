/* The scripts of the renderer's page (webrender_js.h, kernel/docs/browser-js.md) */
#include <kos/web_render_ipc.h>
#include "js_page.h"
#include "js_dom.h"
#include "webrender_dom.h"
#include "webrender_js.h"

/* The engine's memory: part of the renderer's own address space, so a page
   can take no more than this from the system */
static uint8_t heap[WEBJS_HEAP_BYTES] __attribute__((aligned(16)));
static uint8_t stack[WEBJS_STACK_BYTES] __attribute__((aligned(16)));

static unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32u : c; }
static int space(unsigned c) { return c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r'; }

/* s[i..] starts with word (lower case), case folded */
static int starts(const char *s, uint32_t n, uint32_t i, const char *word) {
    for (uint32_t k = 0; word[k]; ++k)
        if (i + k >= n || lower((unsigned char)s[i + k]) != (unsigned char)word[k]) return 0;
    return 1;
}

/* A tag name ends at a delimiter, never inside a longer name (<scripts>) */
static int tag_at(const char *s, uint32_t n, uint32_t i, const char *name) {
    uint32_t len = 0;
    while (name[len]) ++len;
    if (!starts(s, n, i, name)) return 0;
    return i + len < n && (space((unsigned char)s[i + len]) || s[i + len] == '>' || s[i + len] == '/');
}

static int same_type(const char *v, uint32_t n, const char *type) {
    while (n && space((unsigned char)*v)) { ++v; --n; }
    while (n && space((unsigned char)v[n - 1])) --n;
    uint32_t k = 0;
    for (; k < n && type[k]; ++k)
        if (lower((unsigned char)v[k]) != (unsigned char)type[k]) return 0;
    return k == n && !type[k];
}

enum kind { CLASSIC, SKIPPED, DATA };

/* What a <script> with this type attribute is (HTML's list of JavaScript
   MIME types; anything else is a data block, not a script) */
static enum kind script_type(const char *v, uint32_t n, int has_type) {
    static const char *const js[] = {
        "text/javascript", "application/javascript", "application/x-javascript", "text/ecmascript",
        "application/ecmascript", "text/x-javascript", "text/x-ecmascript", "text/jscript", "text/livescript",
        "text/javascript1.0", "text/javascript1.1", "text/javascript1.2", "text/javascript1.3",
        "text/javascript1.4", "text/javascript1.5", "application/x-ecmascript", "text/javascript1.6",
    };
    if (!has_type || same_type(v, n, "")) return CLASSIC;
    if (same_type(v, n, "module")) return SKIPPED;
    for (unsigned i = 0; i < sizeof js / sizeof *js; ++i)
        if (same_type(v, n, js[i])) return CLASSIC;
    return DATA;
}

void webjs_scan(struct webjs_page *page, const char *s, uint32_t n) {
    page->found = page->skipped = page->ran = page->count = 0;
    page->result = KOS_WEB_SCRIPT_NONE;
    page->message[0] = 0;
    uint32_t i = 0;
    while (i < n) {
        if (s[i] != '<') { ++i; continue; }
        if (starts(s, n, i, "<!--")) {                 /* a comment hides its scripts */
            i += 4;
            while (i < n && !starts(s, n, i, "-->")) ++i;
            i += 3;
            continue;
        }
        if (!tag_at(s, n, i + 1, "script")) { ++i; continue; }
        /* The attributes: src, and type */
        uint32_t p = i + 7;
        int has_src = 0, has_type = 0;
        uint32_t type_at = 0, type_len = 0;
        while (p < n && s[p] != '>') {
            if (space((unsigned char)s[p]) || s[p] == '/') { ++p; continue; }
            const uint32_t name = p;
            while (p < n && !space((unsigned char)s[p]) && s[p] != '>' && s[p] != '=' && s[p] != '/') ++p;
            const uint32_t name_len = p - name;
            while (p < n && space((unsigned char)s[p])) ++p;
            uint32_t value = p, value_len = 0;
            if (p < n && s[p] == '=') {
                ++p;
                while (p < n && space((unsigned char)s[p])) ++p;
                if (p < n && (s[p] == '"' || s[p] == '\'')) {
                    const char q = s[p++];
                    value = p;
                    while (p < n && s[p] != q) ++p;
                    value_len = p - value;
                    if (p < n) ++p;
                } else {
                    value = p;
                    while (p < n && !space((unsigned char)s[p]) && s[p] != '>') ++p;
                    value_len = p - value;
                }
            }
            if (name_len == 3 && starts(s, n, name, "src")) has_src = 1;
            if (name_len == 4 && starts(s, n, name, "type") && !has_type) {
                has_type = 1;
                type_at = value;
                type_len = value_len;
            }
        }
        if (p >= n) return;                             /* the tag was cut off */
        const uint32_t body = p + 1;
        /* Its text runs to the first </script> */
        uint32_t end = body;
        while (end < n && !(s[end] == '<' && end + 1 < n && s[end + 1] == '/' && tag_at(s, n, end + 2, "script")))
            ++end;
        if (end >= n) return;                           /* cut short: not run */
        const enum kind kind = script_type(s + type_at, type_len, has_type);
        if (kind == SKIPPED || (kind == CLASSIC && has_src)) ++page->skipped;
        else if (kind == CLASSIC) {
            ++page->found;
            if (page->count < WEBJS_SCRIPTS_MAX) {
                page->script[page->count].offset = body;
                page->script[page->count].length = end - body;
                ++page->count;
            } else ++page->skipped;
        }
        i = end + 8;
    }
}

static uint32_t (*clock_ms)(void);
static uint64_t load_utc_ms;
static uint32_t loaded_at;
static uint64_t now_ms(void) { return clock_ms(); }
/* Date: the browser's time at load, moving with the renderer's clock */
static uint64_t utc_us(void) { return (load_utc_ms + (uint32_t)(clock_ms() - loaded_at)) * 1000u; }

static void copy_message(struct webjs_page *page, const char *m) {
    uint32_t k = 0;
    for (; m[k] && k + 1 < sizeof page->message; ++k) page->message[k] = m[k];
    page->message[k] = 0;
}

static uint32_t kind_of(enum js_page_result r) {
    return r == JS_PAGE_THROWN ? KOS_WEB_SCRIPT_THROWN : r == JS_PAGE_TIME ? KOS_WEB_SCRIPT_TIME
         : r == JS_PAGE_MEMORY ? KOS_WEB_SCRIPT_MEMORY : KOS_WEB_SCRIPT_BROKEN;
}

/* How a script or a task ended: the first reason stays; one that stops the
   page replaces a thrown error. 1 if the page's scripts go on. */
static int note(struct webjs_page *page, enum js_page_result r, const char *message) {
    if (r == JS_PAGE_OK) return 1;
    const uint32_t result = kind_of(r);
    if (page->result == KOS_WEB_SCRIPT_NONE || result != KOS_WEB_SCRIPT_THROWN) {
        page->result = result;
        copy_message(page, message);
    }
    return result == KOS_WEB_SCRIPT_THROWN;
}

/* The scripts' tree, flattened after a task: the renderer's DOM again */
static void take(void *ctx, const char *records, uint32_t length) {
    struct webjs_page *page = ctx;
    const int r = webdom_from_records(page->dom, records, length);
    page->rebuilt = r ? r : 2;
}

static struct js_dom_effects fx;

/* After a task: what it left, and whether the page's scripts go on */
static void effects(struct webjs_page *page, enum js_page_result r, const char *message) {
    if (r == JS_PAGE_OK && fx.error[0]) note(page, JS_PAGE_THROWN, fx.error);   /* a listener's, reported once */
    if (!note(page, r, message)) { page->live = 0; page->next_timer = -1; return; }
    if (r != JS_PAGE_OK) return;
    page->next_timer = fx.next_timer;
    if (fx.focus >= 0) page->focus = fx.focus;
    if (fx.navigation[0]) {
        uint32_t k = 0;
        for (; fx.navigation[k] && k + 1 < sizeof page->navigation; ++k) page->navigation[k] = fx.navigation[k];
        page->navigation[k] = 0;
    }
}

static void begin(struct webjs_page *page) {
    page->rebuilt = 0;
    page->focus = -1;
    page->navigation[0] = 0;
}

void webjs_run(struct webjs_page *page, const char *html, int latin1, uint64_t utc_ms,
               uint32_t (*monotonic_ms)(void), struct web_dom *dom, const char *url, char *scratch, uint32_t cap) {
    page->live = 0;
    page->next_timer = -1;
    page->dom = dom;
    begin(page);
    if (!page->count) return;
    page->result = KOS_WEB_SCRIPT_NONE;              /* no longer pending */
    clock_ms = monotonic_ms;
    load_utc_ms = utc_ms;
    loaded_at = monotonic_ms();
    const struct js_page_limits limits = {heap, sizeof heap, stack, sizeof stack, WEBJS_TIME_MS, now_ms, utc_us};
    if (js_page_open(&limits) != 0) {
        page->result = KOS_WEB_SCRIPT_BROKEN;
        copy_message(page, "the script engine could not start");
        return;
    }
    char message[sizeof page->message];
    /* The page's DOM first: its scripts find document ready to use */
    int with_dom = 0;
    if (dom && scratch) {
        const uint32_t n = webdom_records(dom, scratch, cap);
        const enum js_page_result r = n || dom->count <= 1
            ? js_dom_open(scratch, n, url, WEB_DOM_NODE_MAX, WEB_DOM_DEPTH_MAX, take, page, &fx, message, sizeof message)
            : JS_PAGE_BROKEN;
        if (r == JS_PAGE_BROKEN && !n) copy_message(page, "the page's DOM did not fit");
        with_dom = r == JS_PAGE_OK;
        if (!with_dom && !note(page, r, message)) return;
    }
    for (uint32_t i = 0; i < page->count; ++i) {
        char name[16] = "script ";
        uint32_t v = i + 1u, d = 7;
        char digits[4];
        int t = 0;
        while (v && t < 4) { digits[t++] = (char)('0' + v % 10u); v /= 10u; }
        while (t) name[d++] = digits[--t];
        name[d] = 0;
        const enum js_page_result r = js_page_run(html + page->script[i].offset, page->script[i].length, name,
                                                  latin1 ? JS_PAGE_LATIN1 : 0, message, sizeof message);
        if (r == JS_PAGE_OK) { ++page->ran; continue; }
        if (!note(page, r, message)) return;            /* nothing more runs on a stopped page */
    }
    if (!with_dom) return;
    /* DOMContentLoaded and load; from then on, events and timers */
    page->live = 1;
    effects(page, js_dom_ready(&fx, message, sizeof message), message);
    /* The engine stays as it is: the process ends with the page */
}

int webjs_click(struct webjs_page *page, uint32_t node, int32_t x, int32_t y) {
    begin(page);
    if (!page->live) return 0;
    char message[sizeof page->message];
    int flags = 0;
    effects(page, js_dom_click(node, x, y, &flags, &fx, message, sizeof message), message);
    return flags;
}

int webjs_key(struct webjs_page *page, uint32_t node, const char *key, unsigned modifiers) {
    begin(page);
    if (!page->live) return 0;
    char message[sizeof page->message];
    int flags = 0;
    effects(page, js_dom_key(node, key, modifiers, &flags, &fx, message, sizeof message), message);
    return flags;
}

int webjs_timers(struct webjs_page *page) {
    begin(page);
    if (!page->live || page->next_timer < 0) return 0;
    const uint64_t now = js_page_now_ms();
    if ((int64_t)now < page->next_timer) return 0;
    char message[sizeof page->message];
    effects(page, js_dom_timer(now, &fx, message, sizeof message), message);
    return 1;
}

void webjs_focus(uint32_t node) { js_dom_focus(node); }
void webjs_view(int32_t width, int32_t height) { js_dom_view(width, height); }
