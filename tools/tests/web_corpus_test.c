/* KOs Browser's corpus and invalid-input regressions (#173).
 *
 * Runs every file of a corpus directory through the same engine code the
 * renderer and the browser use, then deterministic mutations of each file:
 *
 *   *.html  DOM -> its <style> sheets (web_page_css) -> CSS cascade -> layout
 *           at three widths -> paint and hit tests
 *   *.css   author sheet over a fixed document
 *   *.http  a response fed to the HTTP/1.1 client in random fragments
 *   urls.txt  "ok URL" / "bad URL" lines, against a fixed base
 *
 * A file named ok-* must succeed, bad-* must fail with an error result and
 * limit-* must fail with the module's LIMIT result. Mutants have no expected
 * result: they must only end with a declared result, leave no partial output
 * and stop within the time budget. Generated cases push every documented
 * limit one step past its value. The sanitizers catch memory errors.
 *
 *   web_corpus_test CORPUS_DIR [MUTANTS_PER_FILE] [SEED]
 *
 * See kernel/docs/browser-maintenance.md.
 */
#define _POSIX_C_SOURCE 200809L
#include "web_css.h"
#include "web_dom.h"
#include "web_layout.h"
#include "web_page_css.h"
#include "web_corpus.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FILE_MAX (64u * 1024u)
#define CASE_BUDGET_S 2.0   /* sanitized host build; the engine's own limits are far lower */

static struct web_dom dom, sheet_dom;
static struct web_css css;
static struct web_layout layout;
static uint32_t pixels[320 * 200];
static uint8_t font[96][8];

unsigned cases, failures;
static double worst;
static char worst_name[320];
const char *current = "";

/* xorshift32: the same mutants on every machine for a given seed */
static uint32_t rng;
static uint32_t next_random(void) {
    rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5;
    return rng;
}
unsigned below(unsigned n) { return n ? next_random() % n : 0; }
static uint32_t hash(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) h = (h ^ (uint8_t)*s++) * 16777619u;
    return h ? h : 1;
}

double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
void timed(double start) {
    const double spent = now_s() - start;
    ++cases;
    if (spent > worst) { worst = spent; snprintf(worst_name, sizeof worst_name, "%s", current); }
    if (spent > CASE_BUDGET_S) FAIL("took %.2f s, over the %.1f s budget", spent, CASE_BUDGET_S);
}

static enum expect expectation(const char *name) {
    if (!strncmp(name, "ok-", 3)) return OK;
    if (!strncmp(name, "bad-", 4)) return BAD;
    if (!strncmp(name, "limit-", 6)) return LIMIT;
    return ANY;
}

/* ---- HTML and CSS ------------------------------------------------------ */

static int depth_of(const struct web_dom *d, uint16_t node) {
    int depth = 0;
    while (node && depth <= (int)WEB_DOM_NODE_MAX) { node = d->nodes[node].parent; ++depth; }
    return depth;
}

static int dom_consistent(const struct web_dom *d) {
    if (d->count > WEB_DOM_NODE_MAX || d->used > WEB_DOM_TEXT_MAX) return 0;
    for (uint16_t i = 1; i <= d->count; ++i) {
        const struct web_dom_node *n = &d->nodes[i];
        if (!n->kind || n->kind >= DOM_KIND_END) return 0;
        if (n->parent >= i && i != 1) return 0;          /* the layout relies on it */
        if (n->first_child > d->count || n->last_child > d->count || n->next > d->count) return 0;
        const uint16_t strings[] = {n->text, n->href, n->src, n->alt, n->title, n->id,
                                    n->classes, n->style, n->value, n->type, n->name, n->placeholder};
        for (unsigned s = 0; s < sizeof strings / sizeof strings[0]; ++s)
            if (strings[s] >= WEB_DOM_TEXT_MAX || (strings[s] && strings[s] >= d->used)) return 0;
        if (depth_of(d, i) > (int)WEB_DOM_DEPTH_MAX + 2) return 0;   /* root and text below the cap */
    }
    return 1;
}

/* Layout, paint and hit tests over a parsed, styled document */
static void lay_out(const struct web_dom *d) {
    static const int widths[] = {320, 800, WEB_LAYOUT_MAX_WIDTH};
    for (unsigned w = 0; w < 3; ++w) {
        const enum web_layout_result r = web_layout_build(d, &css, widths[w], &layout);
        if (r != WEB_LAYOUT_OK && r != WEB_LAYOUT_LIMIT) { FAIL("layout result %d", r); return; }
        if (r != WEB_LAYOUT_OK) continue;
        if (layout.count > WEB_PAINT_LIMIT || layout.height < 0 || layout.height > WEB_LAYOUT_MAX_HEIGHT ||
            layout.width < 0 || layout.width > WEB_LAYOUT_MAX_WIDTH) {
            FAIL("layout out of bounds: %u ops, %dx%d", layout.count, layout.width, layout.height);
            return;
        }
        const struct web_viewport port = {0, 0, 320, 200};
        const struct web_surface surface = {pixels, 320, 200};
        const int bottom = web_layout_scroll(&layout, 200, 1 << 30);
        if (bottom < 0 || bottom > WEB_LAYOUT_MAX_HEIGHT) FAIL("scroll %d", bottom);
        const int scrolls[] = {0, bottom};
        for (unsigned s = 0; s < 2; ++s) {
            uint16_t link = web_layout_hit(&layout, port, scrolls[s], 10, 10);
            (void)web_layout_paint(&layout, port, scrolls[s], link, surface, font);
            for (int y = 0; y < 200; y += 37)
                for (int x = 0; x < 320; x += 41) {
                    uint16_t node = web_layout_hit_node(&layout, port, scrolls[s], x, y);
                    if (node > d->count) FAIL("hit node %u of %u", node, d->count);
                }
        }
    }
}

static char page_sheet[WEB_CSS_BYTES];

static void html(const char *bytes, uint32_t length, const char *author, uint32_t author_len,
                 enum expect expect) {
    const double start = now_s();
    /* The page's own sheets after the author's, as the renderer builds them */
    const uint32_t page_len = web_page_css(bytes, length, author, author_len, WEB_CSS_RULES - 16u,
                                           page_sheet, sizeof page_sheet);
    if (page_len > sizeof page_sheet) FAIL("page sheet of %u bytes", page_len);
    const enum web_dom_result r = web_dom_parse(bytes, length, &dom);
    switch (r) {
    case WEB_DOM_OK:
        if (expect == BAD || expect == LIMIT) FAIL("parsed, expected a failure");
        if (!dom_consistent(&dom)) { FAIL("inconsistent tree"); break; }
        {
            const struct web_css_input ua = {web_css_browser_defaults, web_css_browser_defaults_length};
            const struct web_css_input sheet = {author, author_len};
            enum web_css_result c = web_css_compute(&dom, ua, (struct web_css_input){page_sheet, page_len}, &css);
            /* Past the cascade's budgets the renderer drops the page's sheets */
            if (c == WEB_CSS_LIMIT) c = web_css_compute(&dom, ua, sheet, &css);
            if (c == WEB_CSS_OK) {
                if (css.count != dom.count + 1u && css.count != dom.count) FAIL("css count %u for %u nodes", css.count, dom.count);
                lay_out(&dom);
            } else if (c != WEB_CSS_LIMIT) FAIL("css result %d", c);
            else if (css.count) FAIL("failed cascade kept %u styles", css.count);
            else if (expect == OK) FAIL("css limit on an ok- file");
        }
        break;
    case WEB_DOM_INVALID_UTF8: case WEB_DOM_LIMIT:
        if (expect == OK) FAIL("parse result %d, expected success", r);
        if (expect == LIMIT && r != WEB_DOM_LIMIT) FAIL("parse result %d, expected LIMIT", r);
        if (dom.count || dom.used) FAIL("failed parse left %u nodes", dom.count);
        break;
    default:
        FAIL("undeclared parse result %d", r);
    }
    timed(start);
}

/* An author sheet over a fixed document, which itself must parse */
static void sheet(const char *bytes, uint32_t length, enum expect expect) {
    const double start = now_s();
    const struct web_css_input ua = {web_css_browser_defaults, web_css_browser_defaults_length};
    const enum web_css_result c = web_css_compute(&sheet_dom, ua, (struct web_css_input){bytes, length}, &css);
    if (c == WEB_CSS_OK) {
        if (expect == BAD || expect == LIMIT) FAIL("cascade succeeded, expected a failure");
        lay_out(&sheet_dom);
    } else if (c == WEB_CSS_LIMIT) {
        if (expect == OK) FAIL("css LIMIT on an ok- file");
        if (css.count) FAIL("failed cascade kept %u styles", css.count);
    } else FAIL("undeclared css result %d", c);
    timed(start);
}

/* ---- Mutations --------------------------------------------------------- */

static const char *const tokens[] = {
    "<", ">", "</", "<p>", "<div>", "</div>", "<li>", "<a href='", "&#", "&amp", "&#x110000;",
    "\"", "'", "=", "<!--", "-->", "<script>", "</script>", "<style>", "{", "}", ";", ":",
    "@media", "/*", "*/", "\r\n", "\r\n\r\n", "0\r\n", "ffffffff\r\n", "Content-Length: ",
    "Transfer-Encoding: chunked\r\n", "\xc3", "\xff", "\xf0\x9f", "%", "%2", "//", "..", "\0",
};

static size_t mutate(const unsigned char *in, size_t length, unsigned char *out, size_t cap) {
    if (length > cap) length = cap;
    memcpy(out, in, length);
    const unsigned edits = 1 + below(4);
    for (unsigned e = 0; e < edits; ++e) {
        const size_t at = below((uint32_t)length + 1);
        switch (below(6)) {
        case 0:                                     /* flip a byte */
            if (length) out[at % length] ^= (unsigned char)(1u << below(8));
            break;
        case 1: {                                   /* delete a span */
            size_t n = below(64); if (n > length - at) n = length - at;
            memmove(out + at, out + at + n, length - at - n); length -= n;
            break;
        }
        case 2: {                                   /* duplicate a span, maybe many times */
            size_t n = 1 + below(32); if (n > length - at) n = length - at;
            unsigned times = below(8) == 0 ? 200 : 1 + below(3);
            for (unsigned t = 0; t < times && length + n <= cap; ++t) {
                memmove(out + at + n, out + at, length - at); length += n;
            }
            break;
        }
        case 3: {                                   /* insert a token */
            const char *t = tokens[below(sizeof tokens / sizeof tokens[0])];
            size_t n = t[0] ? strlen(t) : 1;
            if (length + n <= cap) { memmove(out + at + n, out + at, length - at); memcpy(out + at, t, n); length += n; }
            break;
        }
        case 4:                                     /* truncate */
            length = at;
            break;
        default:                                    /* random bytes */
            for (unsigned n = below(8); n && at < length; --n) out[(at + n) % length] = (unsigned char)next_random();
        }
    }
    return length;
}

/* ---- Generated limit cases --------------------------------------------- */

static char big[FILE_MAX * 4];

static size_t repeat(const char *head, const char *unit, unsigned times, const char *tail) {
    size_t n = 0;
    n += (size_t)snprintf(big + n, sizeof big - n, "%s", head);
    for (unsigned i = 0; i < times && n + strlen(unit) + strlen(tail) < sizeof big; ++i)
        n += (size_t)snprintf(big + n, sizeof big - n, "%s", unit);
    n += (size_t)snprintf(big + n, sizeof big - n, "%s", tail);
    return n;
}

static void generated(void) {
    current = "generated: input one byte over WEB_DOM_INPUT_MAX";
    memset(big, 'a', WEB_DOM_INPUT_MAX + 1u);
    html(big, WEB_DOM_INPUT_MAX + 1u, NULL, 0, LIMIT);

    current = "generated: more elements than WEB_DOM_NODE_MAX";
    html(big, (uint32_t)repeat("<body>", "<p>x</p>", WEB_DOM_NODE_MAX, "</body>"), NULL, 0, LIMIT);

    current = "generated: more text than WEB_DOM_TEXT_MAX";
    {
        size_t n = (size_t)snprintf(big, sizeof big, "<p title='");
        memset(big + n, 'b', WEB_DOM_TEXT_MAX); n += WEB_DOM_TEXT_MAX;
        n += (size_t)snprintf(big + n, sizeof big - n, "'>x</p>");
        html(big, (uint32_t)n, NULL, 0, LIMIT);
    }

    current = "generated: nesting deeper than WEB_DOM_DEPTH_MAX";
    html(big, (uint32_t)repeat("<body>", "<div>", WEB_DOM_DEPTH_MAX * 3, "deep"), NULL, 0, ANY);

    current = "generated: author sheet over WEB_CSS_BYTES";
    sheet(big, (uint32_t)repeat("", "p{color:red}", WEB_CSS_BYTES / 12 + 2, ""), LIMIT);

    current = "generated: more rules than WEB_CSS_RULES";
    sheet(big, (uint32_t)repeat("", "a{}", WEB_CSS_RULES + 1, ""), LIMIT);

    corpus_net_generated(big, sizeof big);
}

/* ---- Driver ------------------------------------------------------------ */

static int ends_with(const char *s, const char *suffix) {
    size_t a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

static size_t load(const char *dir, const char *name, unsigned char *out) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(2); }
    size_t n = fread(out, 1, FILE_MAX, f);
    if (!feof(f)) { fprintf(stderr, "%s is over %u bytes\n", path, FILE_MAX); exit(2); }
    fclose(f);
    return n;
}

static int by_name(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s CORPUS_DIR [MUTANTS] [SEED]\n", argv[0]); return 2; }
    const char *dir = argv[1];
    const unsigned mutants = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 300u;
    const uint32_t seed = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 0) : 0x173u;
    for (unsigned i = 0; i < 96; ++i)
        for (unsigned r = 0; r < 8; ++r) font[i][r] = (uint8_t)(i * 37u + r * 11u);

    static const char fixed[] = "<html><head><title>t</title></head><body class=a id=b>"
        "<h1>Title</h1><ul class=nav><li><a href=/>x</a><li>y</ul><section id=main><p>p "
        "<span>s</span><p>q</section><div style='padding:2px'>d</div></body></html>";
    if (web_dom_parse(fixed, sizeof fixed - 1, &sheet_dom) != WEB_DOM_OK) { fprintf(stderr, "fixed document\n"); return 2; }
    if (!corpus_net_init()) { fprintf(stderr, "base URL\n"); return 2; }

    DIR *d = opendir(dir);
    if (!d) { perror(dir); return 2; }
    char *names[256];
    unsigned count = 0;
    for (struct dirent *e; (e = readdir(d)) && count < 256;)
        if (e->d_name[0] != '.') names[count++] = strdup(e->d_name);
    closedir(d);
    qsort(names, count, sizeof names[0], by_name);

    static unsigned char original[FILE_MAX], mutant[FILE_MAX * 2];
    unsigned files = 0;
    for (unsigned i = 0; i < count; ++i) {
        const char *name = current = names[i];
        const size_t length = load(dir, name, original);
        const enum expect expect = expectation(name);
        int kind = ends_with(name, ".html") ? 1 : ends_with(name, ".css") ? 2 :
                   ends_with(name, ".http") ? 3 : !strcmp(name, "urls.txt") ? 4 : 0;
        if (!kind) { fprintf(stderr, "unknown corpus file %s\n", name); return 2; }
        ++files;
        switch (kind) {
        case 1: html((const char *)original, (uint32_t)length, NULL, 0, expect); break;
        case 2: sheet((const char *)original, (uint32_t)length, expect); break;
        case 3: corpus_http(original, length, expect); break;
        case 4: corpus_url_lines((char *)original, length); break;
        }
        char label[300];
        snprintf(label, sizeof label, "%s (mutant)", name);
        current = label;
        rng = hash(name) ^ seed;
        if (!rng) rng = 1;
        for (unsigned m = 0; m < mutants; ++m) {
            const size_t n = mutate(original, length, mutant, sizeof mutant);
            switch (kind) {
            case 1: html((const char *)mutant, (uint32_t)n, NULL, 0, ANY); break;
            case 2: sheet((const char *)mutant, (uint32_t)n, ANY); break;
            case 3: corpus_http(mutant, n, ANY); break;
            case 4: corpus_url((const char *)mutant, n < 2000 ? n : 2000, ANY); break;
            }
        }
        free(names[i]);
    }
    rng = seed ? seed : 1;
    generated();
    printf("web corpus: %u files, %u cases, %u mutants per file, seed 0x%x, worst %.3f s (%s), %u failures\n",
           files, cases, mutants, seed, worst, worst_name, failures);
    return failures ? 1 : 0;
}
