/* The page's DOM, events and task loop for its scripts (#167,
 * kernel/docs/browser-js.md).
 *
 * js_dom.js keeps the scripts' tree in the page's JavaScript context; these
 * functions are the renderer's side of it. The tree goes both ways as
 * records (js_dom.js has the format): the renderer's parsed document in, and
 * after every task that changed it, the tree out, which the renderer turns
 * back into its own DOM and restyles. Node n of the renderer's DOM after a
 * flatten is node n for js_dom_click and js_dom_key.
 *
 * Every call is one task (js_page_task): the page's promise jobs run after
 * it, then the renderer gets what changed through js_dom_effects. A listener
 * that throws never stops the others: its error is reported, once. */
#ifndef KOS_JS_DOM_H
#define KOS_JS_DOM_H

#include "js_page.h"

#define JS_DOM_TASK_MS 1000u          /* each event or timer: a page's scripts have 2 s in all (webrender_js.h) */

/* The record separators */
#define JS_DOM_FIELD '\x1f'
#define JS_DOM_RECORD '\x1e'

/* What a task left for the renderer */
struct js_dom_effects {
    int changed;                      /* the tree changed: flatten() gave a new one */
    int focus;                        /* element.focus(): the node, -1 none */
    int64_t next_timer;               /* the earliest timer, monotonic ms; -1 none */
    char navigation[1232];            /* location.href = ...: the address, "" none */
    char error[128];                  /* a listener's or a timer's uncaught error, "" none */
};

/* Receives the flattened tree (records, not NUL-terminated); runs on the
 * page's stack, before the task ends */
typedef void (*js_dom_take_fn)(void *ctx, const char *records, uint32_t length);

/* Starts the DOM in the page's context (after js_page_open, before its
 * scripts): records is the parsed document, url the page's address.
 * max_nodes and max_depth bound what flatten gives back. */
enum js_page_result js_dom_open(const char *records, uint32_t length, const char *url, uint32_t max_nodes,
                                uint32_t max_depth, js_dom_take_fn take, void *ctx,
                                struct js_dom_effects *out, char *message, uint32_t cap);

/* The page's fetches (#172): each task's new requests go to fn, with
 * the address as the script gave it (no control characters); a cancel
 * (AbortController) comes with url NULL. Set before js_dom_open. */
#define JS_DOM_FETCHES 16u            /* in flight at once */
#define JS_DOM_URL_MAX 1200u
typedef void (*js_dom_fetch_fn)(void *ctx, uint32_t id, const char *url, uint32_t length);
void js_dom_set_fetch(js_dom_fetch_fn fn, void *ctx);

/* A task with no work of its own: its promise jobs, then what the page's
 * scripts left (a changed tree, fetches) */
enum js_page_result js_dom_poll(struct js_dom_effects *out, char *message, uint32_t cap);

/* A fetch ended. failure: why it failed (NULL when it did not); otherwise
 * the HTTP status, the final address, whether a redirect led there, the
 * MIME type and the body (UTF-8, its invalid bytes replaced, or Latin-1) */
struct js_dom_response {
    const char *failure;
    uint32_t status;
    int redirected, latin1;
    const char *url, *type;
    const char *body;
    uint32_t length;
};
enum js_page_result js_dom_fetched(uint32_t id, const struct js_dom_response *response,
                                   struct js_dom_effects *out, char *message, uint32_t cap);

/* The page's scripts ran: DOMContentLoaded and load */
enum js_page_result js_dom_ready(struct js_dom_effects *out, char *message, uint32_t cap);
/* The earliest timer due at now_ms */
enum js_page_result js_dom_timer(uint64_t now_ms, struct js_dom_effects *out, char *message, uint32_t cap);
/* A click on node (0: the page's body); *flags gets JS_DOM_PREVENTED, JS_DOM_TEXT */
enum js_page_result js_dom_click(uint32_t node, int32_t x, int32_t y, int *flags,
                                 struct js_dom_effects *out, char *message, uint32_t cap);
/* A key on node (the focused one, 0 the body): key as the DOM names it
 * ("a", "Enter", "ArrowUp") */
enum js_page_result js_dom_key(uint32_t node, const char *key, unsigned modifiers, int *flags,
                               struct js_dom_effects *out, char *message, uint32_t cap);
#define JS_DOM_SHIFT 1u
#define JS_DOM_CTRL 2u
#define JS_DOM_ALT 4u
#define JS_DOM_PREVENTED 1            /* a listener called preventDefault() */
#define JS_DOM_TEXT 2                 /* a text field used it (the key, or the click's focus) */

/* The renderer's focus and viewport, for document.activeElement and
 * innerWidth (no task: nothing runs) */
void js_dom_focus(uint32_t node);
void js_dom_view(int32_t width, int32_t height);

#endif
