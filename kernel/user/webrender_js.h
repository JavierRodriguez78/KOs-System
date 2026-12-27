/* The scripts of the renderer's page (#162, kernel/docs/browser-js.md).
 *
 * Classic <script> elements run in document order after the page's first
 * frame, in one QuickJS context (js_page.h): inline ones, and external ones
 * (src=) whose source the renderer has the browser fetch from the page's
 * origin when their turn comes (#172). Module scripts are not run; they are
 * counted. All of them share the page's time, heap and stack limits. */
#ifndef KOS_WEBRENDER_JS_H
#define KOS_WEBRENDER_JS_H

#ifndef LIBC__STDINT_H              /* the renderer has KOs's own stdint.h */
#include <stdint.h>
#endif

#include "web_dom.h"
#include "js_dom.h"

#define WEBJS_SCRIPTS_MAX 64u
#define WEBJS_SRC_MAX 1200u            /* an external script's address, at most */
#define WEBJS_TIME_MS 2000u            /* for all of a page's scripts */
#define WEBJS_HEAP_BYTES (6u << 20)
#define WEBJS_STACK_BYTES (1u << 20)

struct webjs_page {
    uint32_t found, skipped, ran;     /* classic scripts; module ones and those that did not load; ran to their end */
    uint32_t result;                  /* KOS_WEB_SCRIPT_* */
    char message[128];
    uint32_t count;                   /* the scripts to run: where they are in the document */
    struct { uint32_t offset, length; uint8_t external; } script[WEBJS_SCRIPTS_MAX];   /* external: the src value */
    uint32_t next;                    /* the next one to run */
    int waiting;                      /* script[next] is external: its source is being fetched */
    int opened;                       /* the engine and the DOM started, and the scripts were not stopped */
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
int webjs_start(struct webjs_page *page, const char *html, int latin1, uint64_t utc_ms,
                uint32_t (*now_ms)(void), struct web_dom *dom, const char *url, char *scratch, uint32_t cap);
/* webjs_start and webjs_external return 1 while page->waiting: the source
 * of the external script page->script[page->next] is wanted. Hand it over
 * with webjs_external (text NULL: it did not load, and counts as not run);
 * the scripts after it run then. 0 once all ran (or the scripts stopped). */
int webjs_external(struct webjs_page *page, const char *text, uint32_t length, int latin1);
/* webjs_start with no network: every external script counts as not loaded */
void webjs_run(struct webjs_page *page, const char *html, int latin1, uint64_t utc_ms,
               uint32_t (*now_ms)(void), struct web_dom *dom, const char *url, char *scratch, uint32_t cap);
/* A fetch() ended (#172): a task, once the DOM started; 1 if it ran */
int webjs_fetched(struct webjs_page *page, uint32_t id, const struct js_dom_response *response);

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
