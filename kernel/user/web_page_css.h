#ifndef KOS_WEB_PAGE_CSS_H
#define KOS_WEB_PAGE_CSS_H

#include <lib/libc/stdint.h>

/* A web page's own style sheets (#174): the text of its <style> elements,
 * in document order, after a base sheet, as one author sheet for
 * web_css_compute. Elements whose media attribute names neither screen nor
 * all are left out, and so are those inside comments and scripts. Linked
 * sheets (<link rel=stylesheet>) are not fetched.
 *
 * The result keeps whole rules only: it stops before the first rule that
 * would take it past `capacity` bytes or past `rules` top-level blocks (an
 * at-rule's block counts as one). Returns its length; out is not
 * terminated. No allocation, no I/O. */
uint32_t web_page_css(const char *html, uint32_t length, const char *base, uint32_t base_length,
                      unsigned rules, char *out, uint32_t capacity);

#endif
