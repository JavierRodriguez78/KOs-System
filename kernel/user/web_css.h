#ifndef KOS_WEB_CSS_H
#define KOS_WEB_CSS_H

#include "web_dom.h"

#define WEB_CSS_BYTES 8192u
#define WEB_CSS_RULES 128u
#define WEB_CSS_DECLS 1024u
#define WEB_CSS_TRANSPARENT 0x01000000u

enum web_css_prop {
    CSS_COLOR, CSS_BACKGROUND_COLOR, CSS_FONT_SIZE, CSS_FONT_WEIGHT, CSS_FONT_FAMILY,
    CSS_MARGIN, CSS_PADDING, CSS_BORDER_WIDTH, CSS_BORDER_COLOR,
    CSS_DISPLAY,            /* CSS_DISPLAY_NONE hides the element; any other value shows it */
    CSS_PROP_COUNT
};
#define CSS_DISPLAY_NONE 1u
enum web_css_font { CSS_SANS, CSS_SERIF, CSS_MONOSPACE };
enum web_css_result { WEB_CSS_OK, WEB_CSS_LIMIT, WEB_CSS_ARGUMENT };

struct web_css_style { uint32_t value[CSS_PROP_COUNT]; };
struct web_css_input { const char *bytes; uint32_t length; };
struct web_css {
    /* Entry n corresponds to DOM node n. A failed pass sets count to zero. */
    struct web_css_style nodes[WEB_DOM_NODE_MAX + 1u];
    uint32_t ranks[WEB_DOM_NODE_MAX + 1u][CSS_PROP_COUNT];
    char scratch[WEB_CSS_BYTES];
    uint16_t count;
};

extern const char web_css_browser_defaults[];
extern const uint32_t web_css_browser_defaults_length;

/* Separate caller-owned buffers; input document must come from web_dom_parse.
 * Author sheet is an explicit input. No imports, fetching or layout. */
enum web_css_result web_css_compute(const struct web_dom *dom, struct web_css_input ua,
                                    struct web_css_input author, struct web_css *out);

#endif
