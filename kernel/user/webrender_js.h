/* The scripts of the renderer's page (#162, kernel/docs/browser-js.md).
 *
 * Classic inline <script> elements run in document order after the page's
 * first frame, in one QuickJS context (js_page.h). External scripts (src=)
 * are not fetched and module scripts are not run; both are counted. Scripts
 * get ECMAScript only, and share the page's time, heap and stack limits.
 * The renderer runs the built-in pages' scripts only, for now (webrender.c). */
#ifndef KOS_WEBRENDER_JS_H
#define KOS_WEBRENDER_JS_H

#ifndef LIBC__STDINT_H              /* the renderer has KOs's own stdint.h */
#include <stdint.h>
#endif

#define WEBJS_SCRIPTS_MAX 64u
#define WEBJS_TIME_MS 2000u            /* for all of a page's scripts */
#define WEBJS_HEAP_BYTES (6u << 20)
#define WEBJS_STACK_BYTES (1u << 20)

struct webjs_page {
    uint32_t found, skipped, ran;     /* inline classic scripts; src= and module ones; ran to their end */
    uint32_t result;                  /* KOS_WEB_SCRIPT_* */
    char message[128];
    uint32_t count;                   /* the scripts to run: where they are in the document */
    struct { uint32_t offset, length; } script[WEBJS_SCRIPTS_MAX];
};

/* Finds the scripts of html (its markup ASCII: UTF-8 or Latin-1). Scripts
 * past WEBJS_SCRIPTS_MAX count as skipped; one without its </script> (a
 * document cut short) is not run. */
void webjs_scan(struct webjs_page *page, const char *html, uint32_t length);

/* Runs them; utc_ms is the time for Date when the page loaded (0 unknown).
 * now_ms is the renderer's monotonic clock. */
void webjs_run(struct webjs_page *page, const char *html, int latin1, uint64_t utc_ms,
               uint32_t (*now_ms)(void));

#endif
