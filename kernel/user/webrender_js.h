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

#include "web_dom.h"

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
    /* The page's DOM and task loop (#167) */
    struct web_dom *dom;              /* rebuilt from the scripts' tree after a task changed it */
    int live;                         /* events and timers reach the scripts */
    int rebuilt;                      /* the last task rebuilt dom: 1 whole, 2 cut; restyle it */
    int focus;                        /* element.focus() asked for this node, -1 none */
    int64_t next_timer;               /* monotonic ms, -1 none */
    char navigation[1232];            /* location.href = ...: the address, "" none */
};

/* Finds the scripts of html (its markup ASCII: UTF-8 or Latin-1). Scripts
 * past WEBJS_SCRIPTS_MAX count as skipped; one without its </script> (a
 * document cut short) is not run. */
void webjs_scan(struct webjs_page *page, const char *html, uint32_t length);

/* Runs them with the page's DOM (#167): dom is the parsed page, which the
 * scripts' changes rebuild; scratch (cap bytes) holds it as records while
 * the scripts' tree is made. utc_ms is the time for Date when the page
 * loaded (0 unknown); now_ms the renderer's monotonic clock. Then
 * DOMContentLoaded and load. */
void webjs_run(struct webjs_page *page, const char *html, int latin1, uint64_t utc_ms,
               uint32_t (*now_ms)(void), struct web_dom *dom, const char *url, char *scratch, uint32_t cap);

/* Tasks after the page's scripts, while page->live. Each may rebuild the DOM
 * (page->rebuilt), ask for the focus or a navigation. */
/* A click on node (0: none drawn there); returns JS_DOM_* flags */
int webjs_click(struct webjs_page *page, uint32_t node, int32_t x, int32_t y);
/* A key on node (the focused one, 0 none); key as the DOM names it */
int webjs_key(struct webjs_page *page, uint32_t node, const char *key, unsigned modifiers);
/* The timers due now; 1 if one ran */
int webjs_timers(struct webjs_page *page);
/* The renderer's focus and viewport, for the next task */
void webjs_focus(uint32_t node);
void webjs_view(int32_t width, int32_t height);

#endif
