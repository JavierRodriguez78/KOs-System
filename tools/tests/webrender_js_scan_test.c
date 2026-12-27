/* Host test of the renderer's script finder (#162, kernel/user/webrender_js.c) */
#include <kos/web_render_ipc.h>    /* first: KOs's own stdint.h, as in the renderer */
#include "js_page.h"
#include "js_dom.h"
#include "webrender_dom.h"
#include "webrender_js.h"
#include <stdio.h>
#include <string.h>

/* The engine is not under test here */
int js_page_open(const struct js_page_limits *l) { (void)l; return -1; }
enum js_page_result js_page_run(const char *s, uint32_t n, const char *name, unsigned f, char *m, uint32_t c)
{ (void)s; (void)n; (void)name; (void)f; (void)m; (void)c; return JS_PAGE_BROKEN; }

uint64_t js_page_now_ms(void) { return 0; }
/* Nor the page's DOM (tools/js_dom_test.py tests it) */
enum js_page_result js_dom_open(const char *r, uint32_t n, const char *u, uint32_t a, uint32_t b, js_dom_take_fn t,
                                void *c, struct js_dom_effects *o, char *m, uint32_t cap)
{ (void)r; (void)n; (void)u; (void)a; (void)b; (void)t; (void)c; (void)o; (void)m; (void)cap; return JS_PAGE_BROKEN; }
enum js_page_result js_dom_ready(struct js_dom_effects *o, char *m, uint32_t c)
{ (void)o; (void)m; (void)c; return JS_PAGE_BROKEN; }
enum js_page_result js_dom_timer(uint64_t t, struct js_dom_effects *o, char *m, uint32_t c)
{ (void)t; (void)o; (void)m; (void)c; return JS_PAGE_BROKEN; }
enum js_page_result js_dom_click(uint32_t n, int32_t x, int32_t y, int *f, struct js_dom_effects *o, char *m, uint32_t c)
{ (void)n; (void)x; (void)y; (void)f; (void)o; (void)m; (void)c; return JS_PAGE_BROKEN; }
enum js_page_result js_dom_key(uint32_t n, const char *k, unsigned mo, int *f, struct js_dom_effects *o, char *m, uint32_t c)
{ (void)n; (void)k; (void)mo; (void)f; (void)o; (void)m; (void)c; return JS_PAGE_BROKEN; }
enum js_page_result js_dom_poll(struct js_dom_effects *o, char *m, uint32_t c)
{ (void)o; (void)m; (void)c; return JS_PAGE_OK; }
enum js_page_result js_dom_fetched(uint32_t id, const struct js_dom_response *r, struct js_dom_effects *o, char *m, uint32_t c)
{ (void)id; (void)r; (void)o; (void)m; (void)c; return JS_PAGE_OK; }
void js_dom_focus(uint32_t n) { (void)n; }
void js_dom_view(int32_t w, int32_t h) { (void)w; (void)h; }
uint32_t webdom_records(const struct web_dom *d, char *o, uint32_t c) { (void)d; (void)o; (void)c; return 0; }
int webdom_from_records(struct web_dom *d, const char *r, uint32_t n) { (void)d; (void)r; (void)n; return 0; }

static uint32_t clock_ms(void) { return 0; }
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static struct webjs_page page;
static void scan(const char *html) { webjs_scan(&page, html, (uint32_t)strlen(html)); }
static int script_is(const char *html, unsigned i, const char *text) {
    return i < page.count && page.script[i].length == strlen(text) &&
           !memcmp(html + page.script[i].offset, text, strlen(text));
}

int main(void) {
    const char *a = "<p>x</p><script>one()</script><SCRIPT type='text/javascript'>two()</SCRIPT >";
    scan(a);
    CHECK(page.found == 2 && page.skipped == 0 && script_is(a, 0, "one()") && script_is(a, 1, "two()"));
    /* External (#172: its src, fetched in turn), module and data blocks; a comment hides a script */
    const char *b = "<script src=x.js>ignored()</script><script type=module>m()</script>"
                    "<script type=application/json>{}</script><!-- <script>hidden()</script> -->"
                    "<script type=\"\">empty_type()</script><script language=javascript nomodule>legacy()</script>";
    scan(b);
    CHECK(page.found == 3 && page.skipped == 1 && script_is(b, 0, "x.js") && page.script[0].external &&
          script_is(b, 1, "empty_type()") && !page.script[1].external && script_is(b, 2, "legacy()"));
    /* src trimmed; an empty one is not run */
    const char *e = "<script src=' /a.js?x=1&amp;y=2 '></script><script src=\"\"></script><script src></script>";
    scan(e);
    CHECK(page.found == 1 && page.skipped == 2 && script_is(e, 0, "/a.js?x=1&amp;y=2") && page.script[0].external);
    /* The text runs to the first </script>, even inside a string; > inside a quoted attribute */
    const char *c = "<script data-x='a>b'>var s = '</scrip'; var t = 1;</script><scripts>no()</scripts>";
    scan(c);
    CHECK(page.found == 1 && script_is(c, 0, "var s = '</scrip'; var t = 1;"));
    /* A document cut short: the unterminated script does not run */
    scan("<script>done()</script><script>cut(");
    CHECK(page.found == 1 && page.count == 1);
    scan("<script type='text/javascript");
    CHECK(page.found == 0);
    /* At most WEBJS_SCRIPTS_MAX; the rest are counted as skipped */
    static char many[8192];
    many[0] = 0;
    for (unsigned i = 0; i < WEBJS_SCRIPTS_MAX + 3; ++i) strcat(many, "<script>x</script>");
    scan(many);
    CHECK(page.found == WEBJS_SCRIPTS_MAX && page.count == WEBJS_SCRIPTS_MAX && page.skipped == 3);
    CHECK(page.result == KOS_WEB_SCRIPT_NONE);
    /* The engine failing to start is reported, not hidden */
    webjs_run(&page, many, 0, 0, clock_ms, 0, "kos:/test", 0, 0);
    CHECK(page.result == KOS_WEB_SCRIPT_BROKEN && strstr(page.message, "could not start"));
    scan("<p>no scripts</p>");
    CHECK(page.found == 0 && page.skipped == 0 && page.count == 0);
    if (!failures) printf("webrender_js scan: PASS\n");
    return failures != 0;
}
