/* A page's JavaScript engine (js_page.h, kernel/docs/browser-js.md) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "js_page.h"
#include "js_runtime.h"
#include "quickjs.h"

static struct js_page_limits page;
static JSRuntime *rt;
static JSContext *ctx;
static uint64_t started, spent;          /* ms: this script's start, earlier scripts' total */
static uint32_t limit_ms;                /* the page's time, or a task's (#167) */
static int timed_out, out_of_memory;
static void (*setup_hook)(JSContext *);
static void (*close_hook)(JSContext *);

/* Calls fn(arg) with the stack pointer at top; returns on the caller's stack */
void kos_js_call_on_stack(void (*fn)(void *), void *arg, void *top);
__asm__(".text\n"
        ".globl kos_js_call_on_stack\n"
        ".type kos_js_call_on_stack, @function\n"
        "kos_js_call_on_stack:\n"
        "    pushl %ebp\n"
        "    movl %esp, %ebp\n"
        "    movl 8(%ebp), %edx\n"          /* fn */
        "    movl 12(%ebp), %ecx\n"         /* arg */
        "    movl 16(%ebp), %esp\n"         /* top */
        "    andl $-16, %esp\n"
        "    subl $12, %esp\n"
        "    pushl %ecx\n"
        "    call *%edx\n"
        "    movl %ebp, %esp\n"
        "    popl %ebp\n"
        "    ret\n"
        ".size kos_js_call_on_stack, .-kos_js_call_on_stack\n");

static void on_page_stack(void (*fn)(void *), void *arg) {
    kos_js_call_on_stack(fn, arg, (uint8_t *)page.stack + page.stack_bytes);
}

static int interrupt(JSRuntime *r, void *opaque) {
    (void)r; (void)opaque;
    if (page.now_ms && spent + (page.now_ms() - started) >= limit_ms) timed_out = 1;
    return timed_out;
}

/* QuickJS's own allocator hooks, which also note that the heap ran out (the
 * engine may then be unable to build its error object) */
#define BLOCK_OVERHEAD 4u
static void *page_malloc(JSMallocState *s, size_t size) {
    void *p = s->malloc_size + size > s->malloc_limit ? 0 : malloc(size);
    if (!p) { out_of_memory = 1; return 0; }
    s->malloc_count++;
    s->malloc_size += malloc_usable_size(p) + BLOCK_OVERHEAD;
    return p;
}
static void page_free(JSMallocState *s, void *p) {
    if (!p) return;
    s->malloc_count--;
    s->malloc_size -= malloc_usable_size(p) + BLOCK_OVERHEAD;
    free(p);
}
static void *page_realloc(JSMallocState *s, void *p, size_t size) {
    if (!p) return size ? page_malloc(s, size) : 0;
    const size_t old = malloc_usable_size(p);
    if (!size) { page_free(s, p); return 0; }
    if (s->malloc_size + size - old > s->malloc_limit) { out_of_memory = 1; return 0; }
    void *q = realloc(p, size);
    if (!q) { out_of_memory = 1; return 0; }
    s->malloc_size += malloc_usable_size(q) - old;
    return q;
}
static size_t page_usable(const void *p) { return malloc_usable_size((void *)p); }
static const JSMallocFunctions page_allocator = {page_malloc, page_free, page_realloc, page_usable};

/* The C functions QuickJS runs below a script need their own stack: a
 * script may use all but this much of the page's stack. */
#define C_STACK_RESERVE (64u * 1024u)

static void open_on_stack(void *arg) {
    int *ok = arg;
    rt = JS_NewRuntime2(&page_allocator, 0);
    if (!rt) return;
    /* Leave the engine room to raise the out-of-memory error itself */
    JS_SetMemoryLimit(rt, page.heap_bytes - page.heap_bytes / 8u);
    JS_SetMaxStackSize(rt, page.stack_bytes > 2u * C_STACK_RESERVE ? page.stack_bytes - C_STACK_RESERVE
                                                                    : page.stack_bytes / 2u);
    JS_SetInterruptHandler(rt, interrupt, 0);
    JS_SetCanBlock(rt, 0);                   /* Atomics.wait throws, as on a browser's main thread */
    ctx = JS_NewContext(rt);
    *ok = ctx != 0;
}

int js_page_open(const struct js_page_limits *limits) {
    page = *limits;
    started = spent = 0;
    limit_ms = page.time_ms;
    timed_out = out_of_memory = 0;
    kos_js_fpu_double();
    kos_js_heap_init(page.heap, page.heap_bytes);
    kos_js_set_clock(page.utc_us);
    int ok = 0;
    on_page_stack(open_on_stack, &ok);
    if (!ok) {
        rt = 0;
        ctx = 0;
        return -1;
    }
    return 0;
}

/* --- running a script ------------------------------------------------------ */

struct run {
    const char *source, *name;
    uint32_t length;
    unsigned flags;
    char *message;
    uint32_t cap;
    enum js_page_result result;
};

static void copy_text(char *out, uint32_t cap, const char *text) {
    if (!cap) return;
    uint32_t n = 0;
    while (text && text[n] && n + 1u < cap) {
        out[n] = text[n] == '\n' || text[n] == '\r' ? ' ' : text[n];
        ++n;
    }
    out[n] = 0;
}

/* "TypeError: x is not a function (script 2, line 3)" */
static void describe(JSValue error, const char *name, char *out, uint32_t cap) {
    const char *text = JS_ToCString(ctx, error);
    copy_text(out, cap, text ? text : "an exception that cannot be shown");
    if (text) JS_FreeCString(ctx, text);
    if (!JS_IsObject(error)) return;
    JSValue stack = JS_GetPropertyStr(ctx, error, "stack");
    const char *s = JS_IsString(stack) ? JS_ToCString(ctx, stack) : 0;
    if (s) {
        /* the first frame: "    at <eval> (page:3:7)" */
        const char *at = strchr(s, '(');
        const char *colon = at ? strchr(at, ':') : 0;
        if (colon) {
            unsigned line = 0;
            for (const char *p = colon + 1; *p >= '0' && *p <= '9'; ++p) line = line * 10u + (unsigned)(*p - '0');
            const uint32_t n = (uint32_t)strlen(out);
            if (line) snprintf(out + n, cap - n, " (%s, line %u)", name, line);
        }
        JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, stack);
}

static enum js_page_result failure(struct run *r) {
    if (timed_out) {
        copy_text(r->message, r->cap, "it ran past the page's time limit");
        return JS_PAGE_TIME;
    }
    JSValue error = JS_GetException(ctx);
    describe(error, r->name, r->message, r->cap);
    JS_FreeValue(ctx, error);
    if (out_of_memory) {
        copy_text(r->message, r->cap, "it ran past the page's memory limit");
        return JS_PAGE_MEMORY;
    }
    return JS_PAGE_THROWN;
}

/* The promise jobs queued so far: 0, or -1 if one threw */
static int drain_jobs(void) {
    for (;;) {
        JSContext *job;
        const int done = JS_ExecutePendingJob(rt, &job);
        if (done == 0) return 0;
        if (done < 0) return -1;
    }
}

static void run_on_stack(void *arg) {
    struct run *r = arg;
    JS_UpdateStackTop(rt);
    if (setup_hook) setup_hook(ctx);
    /* JS_Eval wants UTF-8 and a NUL after it; the heap holds the copy */
    const int latin1 = (r->flags & JS_PAGE_LATIN1) != 0;
    char *text = js_malloc(ctx, (latin1 ? 2u * r->length : r->length) + 1u);
    if (!text) { r->result = failure(r); return; }
    uint32_t n = 0;
    if (!latin1) {
        memcpy(text, r->source, r->length);
        n = r->length;
    } else {
        for (uint32_t i = 0; i < r->length; ++i) {
            const uint8_t c = (uint8_t)r->source[i];
            if (c < 0x80) text[n++] = (char)c;
            else { text[n++] = (char)(0xc0 | c >> 6); text[n++] = (char)(0x80 | (c & 0x3f)); }
        }
    }
    text[n] = 0;
    JSValue v = JS_Eval(ctx, text, n, r->name,
                        JS_EVAL_TYPE_GLOBAL | (r->flags & JS_PAGE_STRICT ? JS_EVAL_FLAG_STRICT : 0));
    js_free(ctx, text);
    if (JS_IsException(v)) { r->result = failure(r); return; }
    JS_FreeValue(ctx, v);
    /* The promise jobs it queued (the microtasks) */
    r->result = drain_jobs() ? failure(r) : JS_PAGE_OK;
}

enum js_page_result js_page_run(const char *source, uint32_t length, const char *name,
                                unsigned flags, char *message, uint32_t cap) {
    if (cap) message[0] = 0;
    if (!ctx) {
        copy_text(message, cap, "the script engine could not start");
        return JS_PAGE_BROKEN;
    }
    if (timed_out) {
        copy_text(message, cap, "the page's time limit was already used up");
        return JS_PAGE_TIME;
    }
    struct run r = {source, name ? name : "script", length, flags, message, cap, JS_PAGE_BROKEN};
    started = page.now_ms ? page.now_ms() : 0;
    out_of_memory = 0;
    on_page_stack(run_on_stack, &r);
    if (page.now_ms) spent += page.now_ms() - started;
    return r.result;
}

uint32_t js_page_elapsed_ms(void) { return (uint32_t)spent; }

/* --- a task (#167) ---------------------------------------------------------- */

struct task {
    int (*fn)(JSContext *, void *);
    void *arg;
    struct run r;
};

static void task_on_stack(void *arg) {
    struct task *t = arg;
    JS_UpdateStackTop(rt);
    if (t->fn(ctx, t->arg) < 0) { t->r.result = failure(&t->r); drain_jobs(); return; }
    t->r.result = drain_jobs() ? failure(&t->r) : JS_PAGE_OK;
}

enum js_page_result js_page_task(int (*fn)(JSContext *, void *), void *arg, uint32_t budget_ms,
                                 const char *name, char *message, uint32_t cap) {
    if (cap) message[0] = 0;
    if (!ctx) {
        copy_text(message, cap, "the script engine could not start");
        return JS_PAGE_BROKEN;
    }
    if (timed_out) {
        copy_text(message, cap, "the page's time limit was already used up");
        return JS_PAGE_TIME;
    }
    struct task t = {fn, arg, {0, name ? name : "task", 0, 0, message, cap, JS_PAGE_BROKEN}};
    /* Its own time, apart from the page's scripts' total */
    const uint64_t page_spent = spent;
    const uint32_t page_limit = limit_ms;
    spent = 0;
    limit_ms = budget_ms;
    started = page.now_ms ? page.now_ms() : 0;
    out_of_memory = 0;
    on_page_stack(task_on_stack, &t);
    spent = page_spent;
    limit_ms = page_limit;
    return t.r.result;
}

int js_page_stopped(void) { return timed_out || !ctx; }

static void close_on_stack(void *arg) {
    (void)arg;
    if (close_hook) close_hook(ctx);
    close_hook = 0;
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
}

void js_page_close(void) {
    if (rt) on_page_stack(close_on_stack, 0);
    rt = 0;
    ctx = 0;
}

JSContext *js_page_context(void) { return ctx; }
void js_page_set_close(void (*hook)(JSContext *)) { close_hook = hook; }
uint64_t js_page_now_ms(void) { return page.now_ms ? page.now_ms() : 0; }
void js_page_set_setup(void (*setup)(JSContext *)) { setup_hook = setup; }
