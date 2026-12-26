#ifndef KOS_WEB_DOM_H
#define KOS_WEB_DOM_H

#include <lib/libc/stdint.h>

#ifndef WEB_DOM_INPUT_MAX   /* a program may raise it for all of its objects */
#define WEB_DOM_INPUT_MAX 12288u
#endif
#ifndef WEB_DOM_NODE_MAX
#define WEB_DOM_NODE_MAX 192u
#endif
#ifndef WEB_DOM_TEXT_MAX
#define WEB_DOM_TEXT_MAX 8192u
#endif
#define WEB_DOM_DEPTH_MAX 24u

enum web_dom_kind {
    DOM_ROOT = 1, DOM_TEXT, DOM_HEAD, DOM_BODY, DOM_TITLE,
    DOM_H1, DOM_H2, DOM_H3, DOM_H4, DOM_H5, DOM_H6,
    DOM_P, DOM_DIV, DOM_SECTION, DOM_UL, DOM_OL, DOM_LI, DOM_A, DOM_IMG, DOM_BR,
    DOM_EM, DOM_STRONG, DOM_SPAN, DOM_PRE, DOM_CODE,
    /* A local form (#167): shown and edited, never sent */
    DOM_FORM, DOM_INPUT, DOM_BUTTON, DOM_LABEL, DOM_KIND_END
};

enum web_dom_result { WEB_DOM_OK, WEB_DOM_INVALID_UTF8, WEB_DOM_LIMIT, WEB_DOM_ARGUMENT };

struct web_dom_node {
    /* Index 0 and string offset 0 mean absent. The document root is node 1. */
    uint16_t kind, parent, first_child, last_child, next;
    uint16_t text, href, src, alt, title, id, classes, style;
    uint16_t value, type, name, placeholder;     /* input and button (#167) */
};

struct web_dom {
    uint16_t count, used;
    struct web_dom_node nodes[WEB_DOM_NODE_MAX + 1u];
    char strings[WEB_DOM_TEXT_MAX];
};

/* Counted UTF-8 input must not overlap out. No filesystem/network callbacks.
 * A failed parse sets count and used to zero; do not consume partial nodes.
 * Contents and attribute values are inert data, not a sanitizer's result. */
const char *web_dom_tag_name(unsigned kind);
/* The kind of a lower-case tag name, 0 for one the DOM does not keep */
unsigned web_dom_kind(const char *name);
enum web_dom_result web_dom_parse(const void *input, uint32_t length, struct web_dom *out);

#endif
