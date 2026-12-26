/* The page's DOM, events and task loop: the renderer's side (js_dom.h,
 * kernel/docs/browser-js.md). js_dom.js is the other side; tools/kos_js_lib.py
 * embeds it as js_dom_prelude.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "js_dom.h"
#include "js_dom_prelude.h"
#include "quickjs.h"

static JSValue api;                 /* what js_dom.js returned; the page never sees it */
static int have_api;
static uint32_t focus_node;
static int32_t view_w, view_h;
static js_dom_take_fn take_fn;
static void *take_ctx;
static js_dom_fetch_fn fetch_fn;
static void *fetch_ctx;

void js_dom_set_fetch(js_dom_fetch_fn fn, void *ctx) { fetch_fn = fn; fetch_ctx = ctx; }

/* "id\x1d=address" starts a fetch, "id\x1d" cancels one; \x1c between */
static void requests(const char *s, uint32_t n) {
    uint32_t i = 0;
    while (i < n) {
        uint32_t end = i;
        while (end < n && s[end] != '\x1c') ++end;
        uint32_t id = 0, k = i;
        while (k < end && s[k] >= '0' && s[k] <= '9') id = id * 10u + (uint32_t)(s[k++] - '0');
        if (fetch_fn && id && k < end && s[k] == '\x1d') {
            if (k + 1 < end && s[k + 1] == '=') fetch_fn(fetch_ctx, id, s + k + 2, end - k - 2);
            else fetch_fn(fetch_ctx, id, 0, 0);
        }
        i = end + 1;
    }
}

void js_dom_focus(uint32_t node) { focus_node = node; }
void js_dom_view(int32_t width, int32_t height) { view_w = width; view_h = height; }

static JSValue monotonic(JSContext *ctx, JSValueConst self, int argc, JSValueConst *argv) {
    (void)self; (void)argc; (void)argv;
    return JS_NewFloat64(ctx, (double)js_page_now_ms());
}

static void copy_out(char *out, uint32_t cap, const char *s, uint32_t n) {
    if (!cap) return;
    if (n >= cap) n = cap - 1u;
    memcpy(out, s, n);
    out[n] = 0;
}

/* api.name(args...), the result as an integer (or -1 if it is not one) */
static int invoke(JSContext *ctx, const char *name, int argc, JSValue *argv, int32_t *result) {
    JSValue fn = JS_GetPropertyStr(ctx, api, name);
    JSValue r = JS_IsFunction(ctx, fn) ? JS_Call(ctx, fn, api, argc, (JSValueConst *)argv)
                                       : JS_ThrowTypeError(ctx, "the page's DOM is broken");
    JS_FreeValue(ctx, fn);
    for (int i = 0; i < argc; ++i) JS_FreeValue(ctx, argv[i]);
    if (JS_IsException(r)) return -1;
    if (result && JS_ToInt32(ctx, result, r) < 0) { JS_FreeValue(ctx, r); return -1; }
    JS_FreeValue(ctx, r);
    return 0;
}

/* After the task's own work: its promise jobs, then what it changed */
static int finish(JSContext *ctx, struct js_dom_effects *out) {
    JSRuntime *rt = JS_GetRuntime(ctx);
    for (;;) {
        JSContext *job;
        const int done = JS_ExecutePendingJob(rt, &job);
        if (done == 0) break;
        if (done < 0) return -1;
    }
    JSValue fn = JS_GetPropertyStr(ctx, api, "take");
    JSValue header = JS_Call(ctx, fn, api, 0, 0);
    JS_FreeValue(ctx, fn);
    if (JS_IsException(header)) return -1;
    size_t n = 0;
    const char *h = JS_ToCStringLen(ctx, &n, header);
    JS_FreeValue(ctx, header);
    if (!h) return -1;
    /* dirty, next timer, navigation, error, fetches */
    const char *field[5] = {h, "", "", "", ""};
    uint32_t len[5] = {0, 0, 0, 0, 0};
    unsigned k = 0;
    for (size_t i = 0; i <= n; ++i) {
        if (i == n || (h[i] == JS_DOM_FIELD && k < 4)) {
            len[k] = (uint32_t)(h + i - field[k]);
            if (++k == 5 || i == n) break;
            field[k] = h + i + 1;
        }
    }
    if (len[4]) requests(field[4], len[4]);
    out->changed = len[0] == 1 && field[0][0] == '1';
    out->next_timer = -1;
    if (len[1] && field[1][0] != '-') {
        int64_t t = 0;
        for (uint32_t i = 0; i < len[1] && field[1][i] >= '0' && field[1][i] <= '9'; ++i)
            t = t * 10 + (field[1][i] - '0');
        out->next_timer = t;
    }
    out->navigation[0] = 0;
    if (len[2] > 1 && field[2][0] == '=') copy_out(out->navigation, sizeof out->navigation, field[2] + 1, len[2] - 1u);
    if (len[3] && !out->error[0]) copy_out(out->error, sizeof out->error, field[3], len[3]);
    JS_FreeCString(ctx, h);
    if (out->changed) {
        fn = JS_GetPropertyStr(ctx, api, "flatten");
        JSValue records = JS_Call(ctx, fn, api, 0, 0);
        JS_FreeValue(ctx, fn);
        if (JS_IsException(records)) return -1;
        size_t rn = 0;
        const char *r = JS_ToCStringLen(ctx, &rn, records);
        JS_FreeValue(ctx, records);
        if (!r) return -1;
        if (take_fn) take_fn(take_ctx, r, (uint32_t)rn);
        JS_FreeCString(ctx, r);
    }
    int32_t focus = -1;
    if (invoke(ctx, "focusAgain", 0, 0, &focus) < 0) return -1;
    out->focus = focus;
    return 0;
}

/* The renderer's focus and viewport, before each task's own work */
static int sync(JSContext *ctx) {
    JSValue a[2] = {JS_NewInt32(ctx, (int32_t)focus_node), JS_UNDEFINED};
    if (invoke(ctx, "focus", 1, a, 0) < 0) return -1;
    a[0] = JS_NewInt32(ctx, view_w);
    a[1] = JS_NewInt32(ctx, view_h);
    return invoke(ctx, "view", 2, a, 0);
}

/* js_page_close: what the DOM kept goes before the context */
static void release(JSContext *ctx) {
    if (have_api) JS_FreeValue(ctx, api);
    have_api = 0;
}

/* --- starting ------------------------------------------------------------- */

struct open_args {
    const char *records, *url;
    uint32_t length, max_nodes, max_depth;
    struct js_dom_effects *out;
};

static int open_task(JSContext *ctx, void *arg) {
    struct open_args *a = arg;
    JSValue prelude = JS_Eval(ctx, js_dom_prelude, sizeof js_dom_prelude - 1u, "dom", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
    if (JS_IsException(prelude)) return -1;
    JSValue limits = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, limits, "url", JS_NewString(ctx, a->url ? a->url : ""));
    JS_SetPropertyStr(ctx, limits, "nodes", JS_NewInt32(ctx, (int32_t)a->max_nodes));
    JS_SetPropertyStr(ctx, limits, "depth", JS_NewInt32(ctx, (int32_t)a->max_depth));
    JS_SetPropertyStr(ctx, limits, "start", JS_NewFloat64(ctx, (double)js_page_now_ms()));
    JS_SetPropertyStr(ctx, limits, "fetches", JS_NewInt32(ctx, (int32_t)JS_DOM_FETCHES));
    JS_SetPropertyStr(ctx, limits, "urlMax", JS_NewInt32(ctx, (int32_t)JS_DOM_URL_MAX));
    JSValue args[2] = {JS_NewCFunction(ctx, monotonic, "now", 0), limits};
    JSValue made = JS_Call(ctx, prelude, JS_UNDEFINED, 2, (JSValueConst *)args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    JS_FreeValue(ctx, prelude);
    if (JS_IsException(made)) return -1;
    if (!JS_IsObject(made)) {
        JS_FreeValue(ctx, made);
        JS_ThrowTypeError(ctx, "the page's DOM did not start");
        return -1;
    }
    api = made;
    have_api = 1;
    js_page_set_close(release);
    JSValue r[1] = {JS_NewStringLen(ctx, a->records, a->length)};
    if (invoke(ctx, "build", 1, r, 0) < 0) return -1;
    return finish(ctx, a->out);
}

enum js_page_result js_dom_open(const char *records, uint32_t length, const char *url, uint32_t max_nodes,
                                uint32_t max_depth, js_dom_take_fn take, void *ctx,
                                struct js_dom_effects *out, char *message, uint32_t cap) {
    take_fn = take;
    take_ctx = ctx;
    have_api = 0;
    memset(out, 0, sizeof *out);
    struct open_args a = {records, url, length, max_nodes, max_depth, out};
    return js_page_task(open_task, &a, JS_DOM_TASK_MS, "dom", message, cap);
}

/* --- tasks ---------------------------------------------------------------- */

enum kind { READY, TIMER, CLICK, KEY, POLL, FETCHED };
struct task_args {
    enum kind kind;
    uint32_t node;
    int32_t x, y;
    uint64_t now;
    const char *key;
    unsigned modifiers;
    int32_t flags;
    struct js_dom_effects *out;
    const struct js_dom_response *response;
};

/* A response's body as a string: UTF-8 (each invalid byte as U+FFFD) or
   Latin-1, through a copy on the page's heap */
static JSValue body_string(JSContext *ctx, const struct js_dom_response *r) {
    const uint8_t *s = (const uint8_t *)r->body;
    const uint32_t n = r->body ? r->length : 0;
    char *text = js_malloc(ctx, 3u * n + 1u);
    if (!text) return JS_EXCEPTION;
    uint32_t o = 0, i = 0;
    while (i < n) {
        const uint8_t c = s[i];
        if (c < 0x80) { text[o++] = (char)c; ++i; continue; }
        if (r->latin1) { text[o++] = (char)(0xc0 | c >> 6); text[o++] = (char)(0x80 | (c & 0x3f)); ++i; continue; }
        uint32_t len = c >= 0xc2 && c <= 0xdf ? 2u : c >= 0xe0 && c <= 0xef ? 3u : c >= 0xf0 && c <= 0xf4 ? 4u : 0u;
        int ok = len && i + len <= n;
        for (uint32_t k = 1; ok && k < len; ++k) ok = (s[i + k] & 0xc0) == 0x80;
        if (ok && len == 3) {
            const uint8_t d = s[i + 1];
            ok = !(c == 0xe0 && d < 0xa0) && !(c == 0xed && d >= 0xa0);   /* overlong, surrogates */
        }
        if (ok && len == 4) {
            const uint8_t d = s[i + 1];
            ok = !(c == 0xf0 && d < 0x90) && !(c == 0xf4 && d >= 0x90);
        }
        if (!ok) { text[o++] = (char)0xef; text[o++] = (char)0xbf; text[o++] = (char)0xbd; ++i; continue; }
        memcpy(text + o, s + i, len);
        o += len;
        i += len;
    }
    text[o] = 0;
    JSValue v = JS_NewStringLen(ctx, text, o);
    js_free(ctx, text);
    return v;
}

static int task(JSContext *ctx, void *arg) {
    struct task_args *t = arg;
    if (!have_api) { JS_ThrowTypeError(ctx, "the page's DOM did not start"); return -1; }
    if (sync(ctx) < 0) return -1;
    JSValue a[5];
    int rc = 0;
    switch (t->kind) {
    case READY: rc = invoke(ctx, "ready", 0, a, 0); break;
    case TIMER:
        a[0] = JS_NewFloat64(ctx, (double)t->now);
        rc = invoke(ctx, "timer", 1, a, 0);
        break;
    case CLICK:
        a[0] = JS_NewInt32(ctx, (int32_t)t->node);
        a[1] = JS_NewInt32(ctx, t->x);
        a[2] = JS_NewInt32(ctx, t->y);
        rc = invoke(ctx, "click", 3, a, &t->flags);
        break;
    case KEY:
        a[0] = JS_NewInt32(ctx, (int32_t)t->node);
        a[1] = JS_NewString(ctx, t->key);
        a[2] = JS_NewBool(ctx, (t->modifiers & JS_DOM_SHIFT) != 0);
        a[3] = JS_NewBool(ctx, (t->modifiers & JS_DOM_CTRL) != 0);
        a[4] = JS_NewBool(ctx, (t->modifiers & JS_DOM_ALT) != 0);
        rc = invoke(ctx, "key", 5, a, &t->flags);
        break;
    case POLL: break;
    case FETCHED: {
        const struct js_dom_response *r = t->response;
        JSValue v[7];
        v[0] = JS_NewInt32(ctx, (int32_t)t->node);
        v[1] = JS_NewString(ctx, r->failure ? r->failure : "");
        v[2] = JS_NewInt32(ctx, (int32_t)r->status);
        v[3] = JS_NewString(ctx, r->url ? r->url : "");
        v[4] = JS_NewBool(ctx, r->redirected != 0);
        v[5] = JS_NewString(ctx, r->type ? r->type : "");
        v[6] = r->failure ? JS_NewString(ctx, "") : body_string(ctx, r);
        if (JS_IsException(v[6])) {
            for (int i = 0; i < 6; ++i) JS_FreeValue(ctx, v[i]);
            return -1;
        }
        rc = invoke(ctx, "fetched", 7, v, 0);
        break;
    }
    }
    if (rc < 0) return -1;
    return finish(ctx, t->out);
}

static enum js_page_result run(struct task_args *t, const char *name, char *message, uint32_t cap) {
    t->out->changed = 0;
    t->out->focus = -1;
    t->out->navigation[0] = 0;
    t->out->error[0] = 0;
    return js_page_task(task, t, JS_DOM_TASK_MS, name, message, cap);
}

enum js_page_result js_dom_ready(struct js_dom_effects *out, char *message, uint32_t cap) {
    struct task_args t = {READY, 0, 0, 0, 0, 0, 0, 0, out, 0};
    return run(&t, "load", message, cap);
}

enum js_page_result js_dom_timer(uint64_t now_ms, struct js_dom_effects *out, char *message, uint32_t cap) {
    struct task_args t = {TIMER, 0, 0, 0, now_ms, 0, 0, 0, out, 0};
    return run(&t, "timer", message, cap);
}

enum js_page_result js_dom_click(uint32_t node, int32_t x, int32_t y, int *flags,
                                 struct js_dom_effects *out, char *message, uint32_t cap) {
    struct task_args t = {CLICK, node, x, y, 0, 0, 0, 0, out, 0};
    const enum js_page_result r = run(&t, "click", message, cap);
    *flags = r == JS_PAGE_OK ? t.flags : 0;
    return r;
}

enum js_page_result js_dom_key(uint32_t node, const char *key, unsigned modifiers, int *flags,
                               struct js_dom_effects *out, char *message, uint32_t cap) {
    struct task_args t = {KEY, node, 0, 0, 0, key, modifiers, 0, out, 0};
    const enum js_page_result r = run(&t, "key", message, cap);
    *flags = r == JS_PAGE_OK ? t.flags : 0;
    return r;
}


enum js_page_result js_dom_poll(struct js_dom_effects *out, char *message, uint32_t cap) {
    struct task_args t = {POLL, 0, 0, 0, 0, 0, 0, 0, out, 0};
    return run(&t, "scripts", message, cap);
}

enum js_page_result js_dom_fetched(uint32_t id, const struct js_dom_response *response,
                                   struct js_dom_effects *out, char *message, uint32_t cap) {
    struct task_args t = {FETCHED, id, 0, 0, 0, 0, 0, 0, out, response};
    return run(&t, "fetch", message, cap);
}
