/* The renderer's DOM as js_dom.h's records, and back (#167,
 * kernel/docs/browser-js.md). The records from the page's scripts are
 * untrusted: whatever they hold, the DOM built from them stays within its
 * budgets, its depth and the tree's order that styling and layout expect. */
#ifndef KOS_WEBRENDER_DOM_H
#define KOS_WEBRENDER_DOM_H

#include "web_dom.h"

/* The document as records in out (not NUL-terminated): its length, or 0 if
 * it does not fit in cap. Node n of dom is record n - 1. */
uint32_t webdom_records(const struct web_dom *dom, char *out, uint32_t cap);

/* Builds dom from records. 1 whole; 2 cut (past the node or text budget, the
 * rest dropped); 0 nothing usable (dom is left empty). Elements the DOM does
 * not keep pass their children to their parent, as the parser does. */
int webdom_from_records(struct web_dom *dom, const char *records, uint32_t length);

#endif
