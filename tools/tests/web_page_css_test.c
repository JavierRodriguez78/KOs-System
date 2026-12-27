/* A web page's own style sheets (#174): kernel/user/web_page_css.c, and the
   sheet it builds applied by the cascade */
#include <stdio.h>
#include <string.h>
#include "../../kernel/user/web_page_css.h"
#include "../../kernel/user/web_css.h"

static char out[WEB_CSS_BYTES];
static struct web_dom dom;
static struct web_css css;
static int failures;

#define CHECK(test) do { if (!(test)) { fprintf(stderr, "line %d: %s\n", __LINE__, #test); ++failures; } } while (0)

static const char *sheet(const char *html, const char *base, unsigned rules, uint32_t capacity) {
    static char text[WEB_CSS_BYTES + 1];
    const uint32_t n = web_page_css(html, (uint32_t)strlen(html), base, (uint32_t)strlen(base), rules, out, capacity);
    memcpy(text, out, n);
    text[n] = 0;
    return text;
}

int main(void) {
    /* Order, case, attributes; separate sheets never run together */
    CHECK(!strcmp(sheet("<p>x</p><style>p{color:red}</style><STYLE TYPE='text/css'>a{color:blue}</STYLE>",
                        "b{}", 128, sizeof out), "b{}\np{color:red}\na{color:blue}\n"));
    /* Media: screen and all kept, print and speech left out */
    CHECK(!strcmp(sheet("<style media=print>p{color:red}</style><style media='screen and (min-width:9px)'>"
                        "i{color:red}</style><style media=all>u{color:red}</style>"
                        "<style media=\"speech\">s{}</style>", "", 128, sizeof out),
                  "i{color:red}\nu{color:red}\n"));
    /* Not inside comments or scripts, nor a tag that only starts like it */
    CHECK(!strcmp(sheet("<!-- <style>p{}</style> --><script>var s='<style>q{}</style>';</script>"
                        "<styles>r{}</styles><style>t{}</style>", "", 128, sizeof out), "t{}\n"));
    /* Whole rules only: past the bytes, or an unfinished rule, is left out */
    CHECK(!strcmp(sheet("<style>a{color:red}b{color:blue}</style>", "", 128, 22), "a{color:red}\n"));
    CHECK(!strcmp(sheet("<style>a{color:red}b{color:bl", "", 128, sizeof out), "a{color:red}\n"));
    /* Blocks: an at-rule's counts as one; braces in comments and strings do not count */
    CHECK(!strcmp(sheet("<style>@media (min-width:1px){p{}q{}}/* } { */a{content:'}'}b{}</style>",
                        "x{}", 3, sizeof out), "x{}\n@media (min-width:1px){p{}q{}}/* } { */a{content:'}'}\n"));
    /* Nothing to read */
    CHECK(!strcmp(sheet("<p>no style</p>", "", 128, sizeof out), ""));
    CHECK(web_page_css(0, 0, 0, 0, 128, out, sizeof out) == 0);
    CHECK(web_page_css("<style>p{}</style>", 18, 0, 0, 128, 0, sizeof out) == 0);

    /* The cascade applies it, selector lists included */
    static const char html[] = "<body><h1>T</h1><p class=note>A <a href=/x>link</a></p><p>B</p></body>";
    CHECK(web_dom_parse(html, sizeof html - 1, &dom) == WEB_DOM_OK);
    const char *page = sheet("<style>h1, .note{color:#ff0000} p a , h1{background-color:#00ff00}"
                             "p:hover, p{margin:7px}</style>", "body{color:#111111}", 128, sizeof out);
    CHECK(web_css_compute(&dom, (struct web_css_input){web_css_browser_defaults, web_css_browser_defaults_length},
                          (struct web_css_input){page, (uint32_t)strlen(page)}, &css) == WEB_CSS_OK);
    int h1 = 0, note = 0, link = 0, plain = 0;
    for (unsigned i = 2; i <= dom.count; ++i) {
        const char *tag = web_dom_tag_name(dom.nodes[i].kind);
        if (!tag) continue;
        if (!strcmp(tag, "h1")) h1 = (int)i;
        else if (!strcmp(tag, "a")) link = (int)i;
        else if (!strcmp(tag, "p") && !note) note = (int)i;
        else if (!strcmp(tag, "p")) plain = (int)i;
    }
    CHECK(h1 && note && link && plain);
    if (h1 && note && link && plain) {
        CHECK(css.nodes[h1].value[CSS_COLOR] == 0xff0000 && css.nodes[note].value[CSS_COLOR] == 0xff0000);
        CHECK(css.nodes[plain].value[CSS_COLOR] == 0x111111);
        CHECK(css.nodes[h1].value[CSS_BACKGROUND_COLOR] == 0x00ff00 &&
              css.nodes[link].value[CSS_BACKGROUND_COLOR] == 0x00ff00);
        /* The part it does not support is skipped, the rest applies */
        CHECK(css.nodes[note].value[CSS_MARGIN] == 7 && css.nodes[plain].value[CSS_MARGIN] == 7);
    }
    if (failures) return 1;
    puts("Web page style sheets (<style>, media, limits, selector lists): PASS");
    return 0;
}
