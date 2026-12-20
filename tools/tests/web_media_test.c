#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "web_url.h"
#include "web_assets.h"
#include "web_font.h"
#include "web_layout.h"
#include "web_media_fixtures.h"
#include "web_progressive_jpeg_fixture.h"

static struct web_image img;
static struct web_dom dom;
static struct web_css css;
static struct web_layout layout;
static uint32_t pixels[128 * 80];
static unsigned char damaged[sizeof(web_fixture_png)];
static const uint8_t ascii[96][8] = {{0}};

static int near(uint32_t rgb, unsigned r, unsigned g, unsigned b) {
    const unsigned color[] = {b, g, r};
    for (unsigned i = 0; i < 3; ++i) {
        const unsigned component = (rgb >> (8u*i)) & 255u;
        if (component + 8 < color[i] || component > color[i] + 8) return 0;
    }
    return 1;
}

int main(void) {
    assert(web_image_decode(web_fixture_png, sizeof(web_fixture_png), &img));
    assert(img.width == 64 && img.height == 32);
    assert(img.pixels[0] == 0xff2aa670u && img.pixels[63] == 0xb432b4dau);
    assert(web_image_decode(web_fixture_jpeg, sizeof(web_fixture_jpeg), &img));
    assert(img.width == 64 && img.height == 32);
    assert(near(img.pixels[0], 20, 66, 136) && near(img.pixels[63], 245, 183, 64));
    assert(!web_image_decode(web_fixture_jpeg, sizeof(web_fixture_jpeg)-2, &img) && !img.width);
    /* Odd dimensions force padded MCU rows in the progressive decoder. */
    assert(web_image_decode(web_fixture_progressive_jpeg, sizeof(web_fixture_progressive_jpeg), &img));
    assert(img.width == 17 && img.height == 9);
    for (unsigned i = 0; i < 17u * 9u; ++i)
        assert(img.pixels[i] == 0xff808080u);
    assert(!web_image_decode(web_fixture_huge, sizeof(web_fixture_huge), &img) && !img.height);
    assert(!web_image_decode(web_fixture_invalid, sizeof(web_fixture_invalid), &img));
    memcpy(damaged, web_fixture_png, sizeof(damaged)); damaged[45] ^= 0x40;
    assert(!web_image_decode(damaged, sizeof(damaged), &img));
    assert(!web_image_decode(web_fixture_png, WEB_IMAGE_MAX_BYTES+1, &img));

    char page[] = "kos:/media";
    assert(web_asset_local(page, "assets/band.png"));
    assert(web_asset_local(page, "assets/band.jpg"));
    assert(!web_asset_local(page, "assets/invalid.png"));
    assert(!web_asset_local(page, "assets/huge.png"));
    assert(!web_asset_local(page, "assets/missing.png"));
    assert(!web_asset_local(page, "https://example.test/assets/band.png"));
    assert(!web_asset_local(page, "file:///assets/band.png"));
    assert(!web_asset_local(page, "kos:/assets/band.png#other"));
    assert(!web_asset_local("kos:/home", "assets/band.png"));

    const uint8_t *fallback = web_font_glyph(0xfffd, ascii);
    assert(memcmp(web_font_glyph(0xf1, ascii), fallback, 8));
    assert(memcmp(web_font_glyph(0xfc, ascii), fallback, 8));
    assert(memcmp(web_font_glyph(0xe9, ascii), fallback, 8));
    assert(web_font_glyph(0x1f600, ascii) == fallback);
    assert(web_font_glyph(0x20ac, ascii) != fallback);

    static const char html[] =
        "<p style='background-color:#22344d'><img src=assets/band.png>"
        "<img src=assets/missing.png alt='Ausente'>"
        "Canci\xc3\xb3n</p>";
    assert(web_dom_parse(html, sizeof(html)-1, &dom) == WEB_DOM_OK);
    assert(web_css_compute(&dom, (struct web_css_input){0},
                           (struct web_css_input){0}, &css) == WEB_CSS_OK);
    assert(web_layout_build_media(&dom, &css, 96, &layout, web_asset_local, page) == WEB_LAYOUT_OK);
    assert(layout.ops[1].kind == WEB_PAINT_IMAGE);
    unsigned found = 0;
    for (unsigned i = 0; i < layout.count; ++i) {
        if (layout.ops[i].character == 'A') found |= 1;
        if (layout.ops[i].character == 0xf3) found |= 2;
    }
    assert(found == 3);
    assert(web_layout_paint(&layout, (struct web_viewport){4,5,96,60}, 0, 0,
                            (struct web_surface){pixels,128,80}, ascii));
    assert(pixels[5*128+4] == 0x2aa670u && pixels[5*128+43] == 0x2d8eb1u);
    puts("Web media PNG/JPEG, Unicode, alpha and local-only fallback: PASS");
    return 0;
}
