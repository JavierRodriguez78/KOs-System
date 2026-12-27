#ifndef KOS_WEB_CSS_CORPUS_H
#define KOS_WEB_CSS_CORPUS_H

#include "web_css.h"

static struct web_dom doc;
static struct web_css css;
static char scratch[WEB_CSS_BYTES + 1];

#define SHEET(lit) (struct web_css_input){lit, sizeof(lit)-1u}
#define V(n, p) css.nodes[(n)].value[(p)]
#define CHECK(test) do { if (!(test)) return __LINE__; } while (0)

static int css_corpus(void) {
    static const char html[] =
        "<body><div id=area class=section style='color:navy'>"
        "<h1 ID=hero class='lead&#32;warm' style='font-weight:600; background-color:#abc'>Heading</h1>"
        "<p class='lead' style='padding:9px!important; color:unset'>First<span>Span</span></p>"
        "<a id=jump href=/ref style='color:blue!important'>Link</a>"
        "<p class=not-lead>Last</p></div></body>";
    CHECK(web_dom_parse(html, sizeof(html)-1, &doc) == WEB_DOM_OK && doc.count == 13);
    CHECK(doc.nodes[4].id && doc.nodes[4].classes && doc.nodes[4].style);
    CHECK(web_css_compute(&doc, SHEET("h1 {color:red!important;font-size:28px} a{font-weight:bold}"),
        SHEET(
            "/* heading area */ DIV .lead { color:green; font-family:serif; margin:4px }"
            "#area H1.lead.warm {font-size:30px; color:blue!important}"
            ".lead {font-size:18px;margin:6px; padding:11px!important}"
            "div .lead {margin:8px;broken; border-width:2px; mystery:func('a;b')}"
            ".lead {margin:3px; border-width:-9px; font-size:bad; border-color:currentColor}"
            "#area #hero {font-weight:bold;font-size:32px}"
            "h1{font-size:48px; background-color:black!important}"
            "p {font-family:initial;padding:7em; color:white; background-color:transparent}"
            "p span {color:inherit; border-color:inherit; margin:initial}"
            "a {color:red!important;background-color:#00ff00; font-weight:normal}"
            "a {background-color:garbage; background-image:url('https://example.test/a;b')}"
            "@import 'https://example.test/';"
            "@media print {p {padding:99px;color:yellow}}"
            "div > p {color:red!important} p:hover {color:red!important}"
            "p {font-size:11px"
        ), &css) == WEB_CSS_OK && css.count == doc.count);

    CHECK(V(4,CSS_COLOR) == 0xff0000 && V(4,CSS_FONT_SIZE) == 32);
    CHECK(V(4,CSS_BACKGROUND_COLOR) == 0 && V(4,CSS_FONT_WEIGHT) == 600);
    CHECK(V(4,CSS_MARGIN) == 8 && V(4,CSS_PADDING) == 11 && V(4,CSS_BORDER_WIDTH) == 2);
    CHECK(V(4,CSS_FONT_FAMILY) == CSS_SERIF && V(4,CSS_BORDER_COLOR) == 0xff0000);
    CHECK(V(5,CSS_COLOR) == 0xff0000 && V(5,CSS_FONT_SIZE) == 32 && V(5,CSS_MARGIN) == 0);
    CHECK(V(6,CSS_COLOR) == 0x000080 && V(6,CSS_PADDING) == 9);
    CHECK(V(6,CSS_BACKGROUND_COLOR) == WEB_CSS_TRANSPARENT && V(6,CSS_MARGIN) == 8);
    CHECK(V(6,CSS_FONT_FAMILY) == CSS_SERIF && V(6,CSS_FONT_SIZE) == 18);
    CHECK(V(8,CSS_COLOR) == 0x000080 && V(8,CSS_BORDER_COLOR) == 0x000080);
    CHECK(V(8,CSS_PADDING) == 0 && V(8,CSS_MARGIN) == 0 && V(8,CSS_FONT_SIZE) == 18);
    CHECK(V(10,CSS_COLOR) == 0x0000ff && V(10,CSS_BACKGROUND_COLOR) == 0x00ff00);
    CHECK(V(10,CSS_FONT_WEIGHT) == 400 && V(10,CSS_FONT_SIZE) == 16);
    CHECK(V(12,CSS_COLOR) == 0xffffff && V(12,CSS_PADDING) == 0 && V(12,CSS_FONT_FAMILY) == CSS_SANS);

    CHECK(web_css_compute(&doc, (struct web_css_input){web_css_browser_defaults,
                         web_css_browser_defaults_length}, SHEET("H1{font-size:26PX}"),
                         &css) == WEB_CSS_OK);
    CHECK(V(4,CSS_FONT_SIZE) == 26 && V(12,CSS_COLOR) == 0x000080 && V(12,CSS_FONT_SIZE) == 16);
    CHECK(web_css_compute(&doc, SHEET(""), SHEET("#area p.LEAD {color: red!important}"
        "body .section p.lead span {font-family:monospace!important} "
        "h1{color:#1z4} p{margin:512px; margin:513px; padding:0; border-width:2px} "
        "#area p.lead{ border-color:#0a1; }"
        "h1,a{background-color:yellow!important} "), &css) == WEB_CSS_OK);
    /* "h1,a": a selector list applies to both (#174) */
    CHECK(V(4,CSS_COLOR) == 0x000080 && V(4,CSS_BACKGROUND_COLOR) == 0xffff00);
    CHECK(V(10,CSS_BACKGROUND_COLOR) == 0xffff00);
    CHECK(V(6,CSS_MARGIN) == 512 && V(6,CSS_PADDING) == 9 && V(6,CSS_BORDER_COLOR) == 0x00aa11);
    CHECK(V(8,CSS_FONT_FAMILY) == CSS_MONOSPACE && V(6,CSS_COLOR) == 0x000080);
    CHECK(V(12,CSS_BORDER_WIDTH) == 2 && V(12,CSS_PADDING) == 0);

    for (unsigned i = 0; i < sizeof(scratch); ++i) scratch[i] = ' ';
    CHECK(web_css_compute(&doc, SHEET(""), (struct web_css_input){scratch, sizeof(scratch)}, &css)
          == WEB_CSS_LIMIT && !css.count);
    for (unsigned i = 0; i < WEB_CSS_RULES + 1u; ++i) {
        scratch[i*3] = 'p'; scratch[i*3+1] = '{'; scratch[i*3+2] = '}';
    }
    CHECK(web_css_compute(&doc, SHEET(""), (struct web_css_input){scratch, WEB_CSS_RULES*3u}, &css)
          == WEB_CSS_OK);
    CHECK(web_css_compute(&doc, SHEET(""), (struct web_css_input){scratch, (WEB_CSS_RULES+1u)*3u}, &css)
          == WEB_CSS_LIMIT && !css.count);
    scratch[0] = 'p'; scratch[1] = '{';
    for (unsigned i = 0; i < WEB_CSS_DECLS + 1u; ++i) {
        scratch[2 + i*2u] = 'a'; scratch[3 + i*2u] = ';';
    }
    scratch[2 + (WEB_CSS_DECLS+1u)*2u] = '}';
    CHECK(web_css_compute(&doc, SHEET(""),
                         (struct web_css_input){scratch, 3+(WEB_CSS_DECLS+1u)*2u}, &css)
          == WEB_CSS_LIMIT && !css.count);
    CHECK(web_css_compute(&doc, SHEET(""), SHEET("p{color:#123}/* incomplete"), &css) == WEB_CSS_OK);
    CHECK(V(12,CSS_COLOR) == 0x112233);
    return 0;
}
#undef SHEET
#undef V
#undef CHECK
#endif
