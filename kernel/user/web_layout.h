#ifndef KOS_WEB_LAYOUT_H
#define KOS_WEB_LAYOUT_H

#include "web_css.h"
#include "web_image.h"

#ifndef WEB_PAINT_LIMIT   /* a program may raise it for all of its objects */
#define WEB_PAINT_LIMIT 3072u
#endif
#define WEB_LAYOUT_MAX_HEIGHT 32760
#define WEB_LAYOUT_MAX_WIDTH 1280   /* a maximized browser on a 1280x800 screen */

enum web_layout_result { WEB_LAYOUT_OK, WEB_LAYOUT_LIMIT, WEB_LAYOUT_ARGUMENT };
enum web_paint_kind { WEB_PAINT_BOX = 1, WEB_PAINT_GLYPH, WEB_PAINT_IMAGE };

struct web_paint {
    int16_t x, y, w, h, left, right;
    uint16_t link;               /* DOM anchor index, or zero */
    uint8_t kind, border, bold;
    uint32_t color, background, character;
    const struct web_image *image;
};
struct web_layout {
    int16_t width, height;        /* document, not framebuffer */
    uint16_t count;
    struct web_paint ops[WEB_PAINT_LIMIT];
};
struct web_viewport { int x, y, w, h; };
struct web_surface { uint32_t *pixels; int w, h; };

enum web_layout_result web_layout_build(const struct web_dom *dom,
    const struct web_css *css, int width, struct web_layout *out);
/* Resolve only already authorized, process-owned images. Results must remain
 * valid until the paint list is discarded. A null result renders alt text. */
typedef const struct web_image *(*web_layout_image_fn)(void *ctx, const char *src);
enum web_layout_result web_layout_build_media(const struct web_dom *dom,
    const struct web_css *css, int width, struct web_layout *out,
    web_layout_image_fn image, void *ctx);
int web_layout_scroll(const struct web_layout *layout, int height, int requested);
uint16_t web_layout_hit(const struct web_layout *layout, struct web_viewport port,
                        int scroll, int x, int y);
int web_layout_anchor_y(const struct web_layout *layout, uint16_t link);
int web_layout_paint(const struct web_layout *layout, struct web_viewport port,
    int scroll, uint16_t focused, struct web_surface surface, const uint8_t font[96][8]);

#endif
