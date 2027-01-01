/* Static HTML/CSS handler (ws_static.h). Freestanding; files only through
 * the fs adapter and the root handle the engine lends. */
#include "ws_static.h"
#include "ws_engine.h"

static void ws_s_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

static int ws_s_is(const char* a, const char* b) {
    size_t i = 0;
    for (; a[i] && b[i]; ++i)
        if (a[i] != b[i]) return 0;
    return a[i] == b[i];
}

static ws_static_job* ws_s_job(ws_static_state* st, ws_handle job) {
    if (job < 0 || job >= WS_STATIC_JOBS || !st->jobs[job].used) return 0;
    return &st->jobs[job];
}

static int32_t ws_s_open(void* ctx, const ws_handler_env* env, const ws_route_match* m,
                         const ws_request* req, ws_handle* job, ws_response_head* head) {
    ws_static_state* st = ctx;
    (void)req;
    uint8_t type;
    if (ws_s_is(m->ext, ".html") || ws_s_is(m->ext, ".htm")) type = WS_CT_HTML;
    else if (ws_s_is(m->ext, ".css")) type = WS_CT_CSS;
    else return WS_E_FORBIDDEN;
    if (!env->fs || env->root == WS_NO_HANDLE) return WS_E_ADAPTER;

    int slot = -1;
    for (int i = 0; i < WS_STATIC_JOBS; ++i)
        if (!st->jobs[i].used) { slot = i; break; }
    if (slot < 0) return WS_E_FULL;

    /* the whole routed path, below the root: "/a/b.html" -> "a/b.html" */
    ws_handle file = WS_NO_HANDLE;
    int32_t r = env->fs->open(env->platform_ctx, env->root, m->target + 1,
                              (uint32_t)(m->target_length - 1), &file);
    if (r) return r > 0 ? WS_E_ADAPTER : r;
    if (file < 0) return WS_E_ADAPTER;
    uint64_t size = 0;
    r = env->fs->size(env->platform_ctx, file, &size);
    if (r || size > env->file_bytes_max) {
        env->fs->close(env->platform_ctx, file);
        return r ? (r > 0 ? WS_E_ADAPTER : r) : WS_E_LIMIT;
    }
    ws_static_job* j = &st->jobs[slot];
    ws_s_zero(j, sizeof *j);
    j->used = 1;
    j->file = file;
    j->size = size;
    *job = slot;
    ws_s_zero(head, sizeof *head);
    head->content_type = type;
    head->content_length = size;
    return WS_OK;
}

static int32_t ws_s_read(void* ctx, const ws_handler_env* env, ws_handle job,
                         void* buf, uint32_t cap, uint32_t* got) {
    ws_static_job* j = ws_s_job(ctx, job);
    *got = 0;
    if (!j) return WS_E_INVALID;
    if (j->cancelled) return WS_E_CANCELLED;
    const uint64_t left = j->size - j->offset;
    const uint32_t want = left < cap ? (uint32_t)left : cap;
    if (want == 0) return WS_OK;
    uint32_t n = 0;
    const int32_t r = env->fs->read(env->platform_ctx, j->file, j->offset, buf, want, &n);
    if (r) return r > 0 ? WS_E_ADAPTER : r;
    if (n > want) return WS_E_ADAPTER;
    if (n == 0) return WS_E_ADAPTER;    /* the file shrank under us: fail, never pad */
    j->offset += n;
    *got = n;
    return WS_OK;
}

static void ws_s_cancel(void* ctx, const ws_handler_env* env, ws_handle job) {
    (void)env;
    ws_static_job* j = ws_s_job(ctx, job);
    if (j) j->cancelled = 1;
}

static void ws_s_close(void* ctx, const ws_handler_env* env, ws_handle job) {
    ws_static_job* j = ws_s_job(ctx, job);
    if (!j) return;
    if (env->fs) env->fs->close(env->platform_ctx, j->file);
    ws_s_zero(j, sizeof *j);
}

static const ws_handler_ops ws_static_ops = { ws_s_open, ws_s_read, ws_s_cancel, ws_s_close };

void ws_static_handler(ws_handler* out, ws_static_state* state) {
    ws_s_zero(out, sizeof *out);
    out->api = WS_HANDLER_API;
    out->kind = WS_HANDLER_STATIC;
    out->ext_count = 3;
    static const char ext[3][6] = { ".html", ".htm", ".css" };
    for (int k = 0; k < 3; ++k)
        for (int i = 0; ext[k][i]; ++i) out->ext[k][i] = ext[k][i];
    static const char id[] = "static";
    for (int i = 0; id[i]; ++i) out->id[i] = id[i];
    out->ops = &ws_static_ops;
    out->ctx = state;
}
