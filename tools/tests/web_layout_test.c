#include <assert.h>
#include <stdio.h>
#include "web_layout.h"

static struct web_dom dom;
static struct web_css css;
static struct web_layout layout;
static uint32_t pixels[128 * 80];
static const uint8_t font[96][8] = {
    ['A' - 32] = {128,64,32,16,8,4,2,1},
    ['B' - 32] = {255,129,129,255,129,129,129,255}
};
static const char html[] =
    "<section style='padding:3px;margin:2px;border-width:2px;border-color:#00ff00;"
    "background-color:#224466;color:white;font-size:16px'>"
    "<p><a href=page style='color:red'>AB AB AB AB AB AB AB AB AB AB AB AB</a></p>"
    "<p>second<br>third</p></section>";
int main(void) {
    assert(web_dom_parse(html, sizeof(html)-1, &dom) == WEB_DOM_OK);
    assert(web_css_compute(&dom, (struct web_css_input){0}, (struct web_css_input){0}, &css) == WEB_CSS_OK);
    assert(web_layout_build(&dom, &css, 96, &layout) == WEB_LAYOUT_OK);
    const int wide = layout.height;
    const struct web_viewport view = {7, 9, 96, 42};
    const struct web_surface s = {pixels, 128, 80};
    for (unsigned i = 0; i < sizeof(pixels)/sizeof(*pixels); ++i) pixels[i] = 0xabcdef;
    assert(web_layout_paint(&layout, view, 0, 0, s, font));
    #define PX(x,y) pixels[(y)*128+(x)]
    assert(PX(9,11) == 0x00ff00 && PX(12,14) == 0x224466);
    assert(PX(21,16) == 0xff0000); /* A is mirrored by the fixture's bit pattern. */
    assert(PX(6,11) == 0xabcdef && PX(9,51) == 0xabcdef && PX(103,14) == 0xabcdef);
    const uint16_t link = web_layout_hit(&layout, view, 0, 15, 17);
    assert(link && dom.nodes[link].kind == DOM_A && web_layout_anchor_y(&layout, link) == 7);
    assert(!web_layout_hit(&layout, view, 0, 15, 51));
    assert(web_layout_paint(&layout, view, 0, link, s, font));
    assert(PX(15,17) == 0x375979);
    assert(web_layout_scroll(&layout, view.h, 30000) == wide - view.h);
    assert(web_layout_build(&dom, &css, 48, &layout) == WEB_LAYOUT_OK && layout.height > wide);
    assert(web_layout_build(&dom, &css, 1, &layout) == WEB_LAYOUT_ARGUMENT && !layout.count);
    for (unsigned i = 0; i < 80; ++i) {
        const int width = i % 2 ? 48 : 96;
        assert(web_layout_build(&dom, &css, width, &layout) == WEB_LAYOUT_OK);
        assert(layout.width == width && layout.height >= wide);
    }
    static char long_text[WEB_PAINT_LIMIT + 1u];
    for (unsigned i = 0; i < sizeof(long_text); ++i) long_text[i] = 'A';
    assert(web_dom_parse(long_text, sizeof(long_text), &dom) == WEB_DOM_OK);
    assert(web_css_compute(&dom, (struct web_css_input){0}, (struct web_css_input){0}, &css) == WEB_CSS_OK);
    assert(web_layout_build(&dom, &css, 96, &layout) == WEB_LAYOUT_LIMIT && !layout.count);
    puts("Web layout geometry, hit-test offsets and pixels: PASS");
    return 0;
}
