/* A page's JavaScript engine (#162, kernel/docs/browser-js.md).
 *
 * One QuickJS runtime and context per document, inside the document's
 * renderer process. ECMAScript only: there are no browser APIs (no window,
 * document, console, timers, fetch or modules), and QuickJS's OS library is not
 * built. The engine stops a script that runs past its time, its heap or its
 * stack. The host's Test262 runner (tools/js_test262.py) drives the engine
 * through these same functions. */
#ifndef KOS_JS_PAGE_H
#define KOS_JS_PAGE_H

#ifndef LIBC__STDINT_H              /* the renderer has KOs's own stdint.h */
#include <stdint.h>
#endif

struct JSContext;

struct js_page_limits {
    void *heap;                 /* the engine's whole heap, 8-byte aligned */
    uint32_t heap_bytes;
    void *stack;                /* scripts run on this stack, 16-byte aligned */
    uint32_t stack_bytes;
    uint32_t time_ms;           /* for all scripts of the page together */
    uint64_t (*now_ms)(void);   /* monotonic, for the time limit */
    uint64_t (*utc_us)(void);   /* Date's clock, or null: Date starts at the epoch */
};

enum js_page_result {
    JS_PAGE_OK,                 /* it ran to the end */
    JS_PAGE_THROWN,             /* it threw (including SyntaxError and stack overflow) */
    JS_PAGE_TIME,               /* stopped: past the page's time */
    JS_PAGE_MEMORY,             /* stopped: past the page's heap */
    JS_PAGE_BROKEN              /* the engine could not start */
};

/* Starts the page's engine. Returns 0, or -1 if it does not fit its heap. */
int js_page_open(const struct js_page_limits *limits);

/* Runs one classic script (not NUL-terminated) on the page's stack, then the
 * promise jobs it queued. The source is UTF-8, or Latin-1 with JS_PAGE_LATIN1.
 * On anything but JS_PAGE_OK, message receives a one-line reason ending in
 * "(NAME, line N)" when the engine knows the line (truncated to cap). */
#define JS_PAGE_STRICT 1u           /* force strict mode */
#define JS_PAGE_LATIN1 2u
enum js_page_result js_page_run(const char *source, uint32_t length, const char *name,
                                unsigned flags, char *message, uint32_t cap);

/* One task after the page's scripts (#167: an event, a timer): fn(ctx, arg)
 * runs on the page's stack with budget_ms of its own, then the promise jobs it
 * queued. fn returns 0, or -1 with an exception pending. A task past its time
 * stops the page's scripts, as one past the page's time does. */
enum js_page_result js_page_task(int (*fn)(struct JSContext *, void *), void *arg, uint32_t budget_ms,
                                 const char *name, char *message, uint32_t cap);
/* Nothing more runs: the page's scripts were stopped (time), or never started */
int js_page_stopped(void);

/* The milliseconds the page's scripts have used so far */
uint32_t js_page_elapsed_ms(void);

/* Releases every object. js_page_open may start a new page afterwards. */
void js_page_close(void);

/* For the Test262 runner: the context, and a hook run on the page's stack
 * just before each script (to add $262 and print to new contexts). */
struct JSContext *js_page_context(void);
void js_page_set_setup(void (*setup)(struct JSContext *));
/* Run on the page's stack by js_page_close, before the context goes: to
 * release the values a caller kept (#167) */
void js_page_set_close(void (*hook)(struct JSContext *));
/* The page's monotonic clock, in ms */
uint64_t js_page_now_ms(void);

#endif
