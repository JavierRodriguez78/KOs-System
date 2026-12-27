/* The page's DOM, events and timers on the host (#167, tools/js_dom_test.py).
 *
 * A static i386 Linux program with no C library, as js_test262_host.c: it
 * links the renderer's own code for scripts (webrender_js.c, webrender_dom.c,
 * web_dom.c) and libkosjs.a with js_dom.c, and drives them as the renderer
 * does. stdin carries commands, one a line:
 *   PAGE LENGTH, then LENGTH bytes of HTML: parse it and run its scripts
 *   CLICK ID      a click on the element with that id (- for none)
 *   KEY ID KEY    a key on that element (- for the body): "a", "Enter", "Space"
 *   WAIT MS       the clock moves MS on; the timers due run
 *   FOCUS ID      the renderer's focus
 *   URL ADDRESS   the next PAGE's address (kos:/test by default)
 *   FILE ADDRESS STATUS TYPE LENGTH, then LENGTH bytes: what the "browser"
 *                 answers for that address, as the page wrote it (#172);
 *                 an address with no FILE is refused as another origin
 *   SERVE         answer the page's fetches asked so far, in order
 * External scripts are answered as soon as their turn comes. After each
 * command, stdout gets one line: "STATE result=N live=N rebuilt=N focus=ID
 * flags=N nav=ADDRESS timer=MS ran=N found=N skipped=N asked=N cancelled=N
 * msg=TEXT", then "DOM " and the renderer's DOM as HTML. */
#include <lib/libc/stdint.h>
#include <lib/libc/string.h>
#include <kos/web_render_ipc.h>
#include "web_dom.h"
#include "js_dom.h"
#include "webrender_js.h"

void kos_js_set_fatal(void (*fatal_fn)(const char *));

static int32_t sys(int32_t n, int32_t a, int32_t b, int32_t c) {
    int32_t r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}
static void __attribute__((noreturn)) quit(int code) { for (;;) sys(1, code, 0, 0); }
static void out(const char *p, uint32_t n) {
    while (n) {
        const int32_t w = sys(4, 1, (int32_t)(uintptr_t)p, (int32_t)n);
        if (w <= 0) quit(3);
        p += w;
        n -= (uint32_t)w;
    }
}
static void outs(const char *s) { out(s, (uint32_t)strlen(s)); }
static void outn(int64_t v) {
    char d[24];
    int k = 0, neg = v < 0;
    uint64_t u = neg ? (uint64_t)(-v) : (uint64_t)v;
    do { d[k++] = (char)('0' + u % 10u); u /= 10u; } while (u);
    if (neg) outs("-");
    while (k) out(&d[--k], 1);
}

/* The clock: the real one, moved on by WAIT (the time limits stay real) */
static uint32_t offset;
static uint32_t clock_ms(void) {
    int32_t ts[2] = {0, 0};
    sys(265, 1, (int32_t)(uintptr_t)ts, 0);
    return (uint32_t)ts[0] * 1000u + (uint32_t)ts[1] / 1000000u + offset;
}

static uint8_t in_buf[65536];
static uint32_t in_pos, in_len;
static int in_byte(void) {
    if (in_pos == in_len) {
        const int32_t r = sys(3, 0, (int32_t)(uintptr_t)in_buf, sizeof in_buf);
        if (r <= 0) return -1;
        in_pos = 0;
        in_len = (uint32_t)r;
    }
    return in_buf[in_pos++];
}

static struct web_dom dom;
static struct webjs_page js;
static char html[WEB_DOM_INPUT_MAX];
static char scratch[WEB_DOM_INPUT_MAX];
static int flags;
static char page_url[256] = "kos:/test";

/* The "browser": its answers, and the fetches waiting for one */
static struct { char url[128], type[64]; uint32_t status, offset, length; } files[16];
static uint32_t file_count;
static char file_data[1u << 18];
static uint32_t file_used;
static struct { uint32_t id; char url[128]; } asked[32];
static uint32_t asked_count, asked_total, cancelled_total;

static void copy_text(char *out, uint32_t cap, const char *s, uint32_t n) {
    if (n >= cap) n = cap - 1u;
    memcpy(out, s, n);
    out[n] = 0;
}
static int file_for(const char *url, uint32_t n) {
    for (uint32_t i = 0; i < file_count; ++i)
        if (strlen(files[i].url) == n && !memcmp(files[i].url, url, n)) return (int)i;
    return -1;
}
static void page_fetch(void *ctx, uint32_t id, const char *url, uint32_t n) {
    (void)ctx;
    if (!url) {
        ++cancelled_total;
        for (uint32_t i = 0; i < asked_count; ++i)
            if (asked[i].id == id) { asked[i] = asked[--asked_count]; break; }
        return;
    }
    ++asked_total;
    if (asked_count == sizeof asked / sizeof *asked) return;
    asked[asked_count].id = id;
    copy_text(asked[asked_count++].url, sizeof asked[0].url, url, n);
}
static void serve_scripts(void) {
    while (js.waiting) {
        const int f = file_for(html + js.script[js.next].offset, js.script[js.next].length);
        const int good = f >= 0 && files[f].status >= 200 && files[f].status < 300;
        webjs_external(&js, good ? file_data + files[f].offset : 0, good ? files[f].length : 0, 0);
    }
}
static void serve(void) {
    const uint32_t n = asked_count;
    static struct { uint32_t id; char url[128]; } now[32];
    memcpy(now, asked, sizeof now);
    asked_count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const int f = file_for(now[i].url, (uint32_t)strlen(now[i].url));
        struct js_dom_response r = {"blocked: not the page's origin (another origin)", 0, 0, 0, 0, 0, 0, 0};
        if (f >= 0) {
            r.failure = 0;
            r.status = files[f].status;
            r.redirected = 0;
            r.url = files[f].url;
            r.type = files[f].type;
            r.body = file_data + files[f].offset;
            r.length = files[f].length;
        }
        webjs_fetched(&js, now[i].id, &r);
    }
}

/* The node with this id attribute, 0 for none */
static uint32_t find(const char *id) {
    for (uint32_t i = 2; i <= dom.count; ++i)
        if (dom.nodes[i].kind != DOM_TEXT && dom.nodes[i].id && !strcmp(dom.strings + dom.nodes[i].id, id)) return i;
    return 0;
}

static void dump_node(uint16_t i) {
    const struct web_dom_node *n = &dom.nodes[i];
    if (n->kind == DOM_TEXT) { outs(dom.strings + n->text); return; }
    const char *tag = web_dom_tag_name(n->kind);
    if (n->kind != DOM_ROOT) {
        outs("<"); outs(tag);
        static const char *const names[] = {"href", "src", "alt", "title", "id", "class", "style", "value", "type",
                                            "name", "placeholder"};
        const uint16_t v[] = {n->href, n->src, n->alt, n->title, n->id, n->classes, n->style, n->value, n->type,
                              n->name, n->placeholder};
        for (unsigned k = 0; k < 11; ++k)
            if (v[k]) { outs(" "); outs(names[k]); outs("=\""); outs(dom.strings + v[k]); outs("\""); }
        outs(">");
    }
    for (uint16_t c = n->first_child; c; c = dom.nodes[c].next) dump_node(c);
    if (n->kind != DOM_ROOT) { outs("</"); outs(tag); outs(">"); }
}

static void report(void) {
    outs("STATE result="); outn(js.result);
    outs(" live="); outn(js.live);
    outs(" rebuilt="); outn(js.rebuilt);
    outs(" focus=");
    if (js.focus > 1 && (uint32_t)js.focus <= dom.count && dom.nodes[js.focus].id)
        outs(dom.strings + dom.nodes[js.focus].id);
    else outn(js.focus);
    outs(" flags="); outn(flags);
    outs(" nav="); outs(js.navigation);
    outs(" timer="); outn(js.next_timer < 0 ? -1 : js.next_timer - (int64_t)clock_ms());
    outs(" ran="); outn(js.ran);
    outs(" found="); outn(js.found);
    outs(" skipped="); outn(js.skipped);
    outs(" asked="); outn(asked_total);
    outs(" cancelled="); outn(cancelled_total);
    outs(" msg="); outs(js.message);
    outs("\nDOM ");
    if (dom.count) dump_node(1);
    outs("\n");
}

static void fatal(const char *why) { outs("BROKEN "); outs(why); outs("\n"); quit(2); }

static const char *word(char **p) {
    while (**p == ' ') ++*p;
    const char *w = *p;
    while (**p && **p != ' ') ++*p;
    if (**p) *(*p)++ = 0;
    return w;
}
static uint32_t number(const char *s) {
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0');
    return v;
}

static void js_fatal(const char *why) { fatal(why); }

static int main_c(void) {
    char line[256];
    kos_js_set_fatal(js_fatal);
    for (;;) {
        uint32_t n = 0;
        int c;
        while ((c = in_byte()) >= 0 && c != '\n') if (n + 1 < sizeof line) line[n++] = (char)c;
        if (c < 0 && !n) return 0;
        line[n] = 0;
        char *p = line;
        const char *cmd = word(&p);
        flags = 0;
        if (!strcmp(cmd, "PAGE")) {
            const uint32_t length = number(word(&p));
            if (length >= sizeof html) fatal("page too large");
            for (uint32_t i = 0; i < length; ++i) {
                if ((c = in_byte()) < 0) fatal("truncated page");
                html[i] = (char)c;
            }
            offset = 0;
            if (web_dom_parse(html, length, &dom) != WEB_DOM_OK) fatal("the page does not parse");
            webjs_scan(&js, html, length);
            webjs_focus(0);
            webjs_view(800, 600);
            js_dom_set_fetch(page_fetch, 0);
            if (webjs_start(&js, html, 0, 1798243200000ull, clock_ms, &dom, page_url, scratch, sizeof scratch))
                serve_scripts();
        } else if (!strcmp(cmd, "URL")) {
            const char *u = word(&p);
            copy_text(page_url, sizeof page_url, u, (uint32_t)strlen(u));
            continue;
        } else if (!strcmp(cmd, "FILE")) {
            if (file_count == sizeof files / sizeof *files) fatal("too many files");
            const char *u = word(&p);
            copy_text(files[file_count].url, sizeof files[0].url, u, (uint32_t)strlen(u));
            files[file_count].status = number(word(&p));
            const char *t = word(&p);
            copy_text(files[file_count].type, sizeof files[0].type, strcmp(t, "-") ? t : "", strcmp(t, "-") ? (uint32_t)strlen(t) : 0);
            const uint32_t length = number(word(&p));
            if (length > sizeof file_data - file_used) fatal("files too large");
            for (uint32_t i = 0; i < length; ++i) {
                if ((c = in_byte()) < 0) fatal("truncated file");
                file_data[file_used + i] = (char)c;
            }
            files[file_count].offset = file_used;
            files[file_count++].length = length;
            file_used += length;
            continue;
        } else if (!strcmp(cmd, "SERVE")) {
            serve();
        } else if (!strcmp(cmd, "CLICK")) {
            const char *id = word(&p);
            flags = webjs_click(&js, strcmp(id, "-") ? find(id) : 0, 10, 20);
        } else if (!strcmp(cmd, "KEY")) {
            const char *id = word(&p);
            const char *key = word(&p);
            flags = webjs_key(&js, strcmp(id, "-") ? find(id) : 0, strcmp(key, "Space") ? key : " ", 0);
        } else if (!strcmp(cmd, "WAIT")) {
            offset += number(word(&p));
            while (webjs_timers(&js)) {}
        } else if (!strcmp(cmd, "FOCUS")) {
            webjs_focus(find(word(&p)));
        } else fatal("unknown command");
        report();
    }
}

void start_c(uint32_t *sp) { (void)sp; quit(main_c()); }
__asm__(".text\n.globl _start\n_start:\n"
        "    xorl %ebp, %ebp\n"
        "    movl %esp, %eax\n"
        "    andl $-16, %esp\n"
        "    subl $12, %esp\n"
        "    pushl %eax\n"
        "    call start_c\n"
        "    hlt\n");
