/* Response transport (ws_exchange.h). Freestanding; it reaches the handler
 * only through its ops and the environment the engine lends. */
#include "ws_exchange.h"

static void ws_x_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

uint16_t ws_http_status(int32_t result) {
    switch (result) {
    case WS_OK: return 200;
    case WS_E_INVALID: return 400;
    case WS_E_FORBIDDEN: case WS_E_LIMIT: return 403;
    case WS_E_NOT_FOUND: return 404;
    case WS_E_METHOD: return 405;
    case WS_E_TOO_LONG: return 414;
    case WS_E_HEADERS: return 431;
    case WS_E_AGAIN: case WS_E_FULL: case WS_E_TIMEOUT: case WS_E_STATE: return 503;
    default: return 500;
    }
}

static void ws_x_end_job(ws_engine* e, ws_exchange* x, int cancel) {
    const ws_handler* h = &e->handlers[x->handler];
    ws_handler_env env;
    ws_engine_handler_env(e, x->handler, &env);
    if (cancel) h->ops->cancel(h->ctx, &env, x->job);
    h->ops->close(h->ctx, &env, x->job);
    x->job = WS_NO_HANDLE;
}

static int32_t ws_x_fail(ws_engine* e, ws_exchange* x, int32_t code, uint8_t state) {
    if (x->job != WS_NO_HANDLE) ws_x_end_job(e, x, 1);
    x->state = state;
    x->result = code;
    return code;
}

/* What a handler of this kind may label its body as. */
static int ws_type_allowed(uint8_t kind, uint8_t type) {
    if (type == WS_CT_HTML || type == WS_CT_CSS) return 1;
    return kind == WS_HANDLER_DYNAMIC && type == WS_CT_TEXT;
}

int32_t ws_exchange_begin(ws_engine* e, const ws_request* req, ws_exchange* x) {
    if (!e || !req || !x) return WS_E_INVALID;
    ws_x_zero(x, sizeof *x);
    x->job = WS_NO_HANDLE;
    x->method = req->method;
    x->state = WS_X_FAILED;
    if (e->state != WS_STATE_RUNNING) return x->result = WS_E_STATE;
    if (req->method != WS_METHOD_GET && req->method != WS_METHOD_HEAD) return x->result = WS_E_METHOD;

    int32_t r = ws_route_request(e, req, &x->match);
    if (r) return x->result = r;
    x->handler = x->match.handler;
    const ws_handler* h = &e->handlers[x->handler];
    ws_handler_env env;
    ws_engine_handler_env(e, x->handler, &env);

    ws_handle job = WS_NO_HANDLE;
    ws_response_head head;
    ws_x_zero(&head, sizeof head);
    r = h->ops->open(h->ctx, &env, &x->match, req, &job, &head);
    if (r > 0 || (r == WS_OK && job < 0)) return x->result = WS_E_ADAPTER;
    if (r) return x->result = r;
    x->job = job;

    /* the core decides what may leave: checked before any byte is sent */
    if (head.flags || head.reserved || !ws_type_allowed(h->kind, head.content_type) ||
        head.content_length > e->config.file_bytes_max)
        return ws_x_fail(e, x, WS_E_HANDLER, WS_X_FAILED);
    x->head = head;
    x->result = WS_OK;
    if (req->method == WS_METHOD_HEAD || head.content_length == 0) {
        ws_x_end_job(e, x, 0);
        x->state = WS_X_DONE;
        return WS_OK;
    }
    x->deadline_ms = 0;
    x->state = WS_X_STREAMING;
    return WS_OK;
}

int32_t ws_exchange_read(ws_engine* e, ws_exchange* x, void* buf, uint32_t cap, uint32_t* got) {
    if (!e || !x || !got) return WS_E_INVALID;
    *got = 0;
    if (x->state == WS_X_DONE) return WS_OK;
    if (x->state != WS_X_STREAMING) return x->result ? x->result : WS_E_STATE;
    if (!buf || cap == 0) return WS_E_INVALID;

    const uint64_t left = x->head.content_length - x->sent;
    const uint32_t want = left < cap ? (uint32_t)left : cap;
    const ws_handler* h = &e->handlers[x->handler];
    ws_handler_env env;
    ws_engine_handler_env(e, x->handler, &env);
    uint32_t n = 0;
    const int32_t r = h->ops->read(h->ctx, &env, x->job, buf, want, &n);
    if (r == WS_E_AGAIN) {
        const uint64_t now = e->platform.clock->monotonic_ms(e->platform.ctx);
        if (!x->deadline_ms) x->deadline_ms = now + e->config.send_timeout_ms;
        else if (now > x->deadline_ms) return ws_x_fail(e, x, WS_E_TIMEOUT, WS_X_FAILED);
        return WS_E_AGAIN;
    }
    x->deadline_ms = 0;
    if (r) return ws_x_fail(e, x, r > 0 ? WS_E_ADAPTER : r, WS_X_FAILED);
    if (n > want) return ws_x_fail(e, x, WS_E_HANDLER, WS_X_FAILED);     /* more than asked */
    if (n == 0) return ws_x_fail(e, x, WS_E_HANDLER, WS_X_FAILED);       /* ended short */
    x->sent += n;
    *got = n;
    if (x->sent == x->head.content_length) {
        ws_x_end_job(e, x, 0);
        x->state = WS_X_DONE;
    }
    return WS_OK;
}

void ws_exchange_cancel(ws_engine* e, ws_exchange* x) {
    if (!e || !x || x->state != WS_X_STREAMING) return;
    ws_x_fail(e, x, WS_E_CANCELLED, WS_X_CANCELLED);
}
