/* Connection service (ws_server.h). Freestanding: sockets through the
 * engine's net adapter (HTTPS: its TLS adapter), files only through the
 * handlers. */
#include "ws_server.h"

static void ws_sv_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

static uint64_t ws_sv_now(const ws_server* s) {
    const ws_platform* p = &s->engine->platform;
    return p->clock->monotonic_ms(p->ctx);
}

static void ws_sv_count_open(ws_server* s, int delta) {
    s->stats.open = (uint32_t)((int32_t)s->stats.open + delta);
    if (s->stats.open > s->stats.peak) s->stats.peak = s->stats.open;
    s->engine->connections = s->stats.open;
}

/* Application bytes of a connection: in clear, or through its TLS session */
static int32_t ws_sv_recv(ws_server* s, ws_conn* c, void* buf, uint32_t cap, uint32_t* got) {
    const ws_platform* p = &s->engine->platform;
    return c->secure ? p->tls->recv(p->ctx, c->session, buf, cap, got)
                     : p->net->recv(p->ctx, c->sock, buf, cap, got);
}
static int32_t ws_sv_send(ws_server* s, ws_conn* c, const void* buf, uint32_t len, uint32_t* sent) {
    const ws_platform* p = &s->engine->platform;
    return c->secure ? p->tls->send(p->ctx, c->session, buf, len, sent)
                     : p->net->send(p->ctx, c->sock, buf, len, sent);
}

/* Ends a connection: the exchange cancelled if it was still streaming, the
 * TLS session freed, the socket closed (the adapter sends FIN when it can,
 * else revokes it). */
static void ws_sv_end(ws_server* s, ws_conn* c, uint8_t end) {
    ws_engine* e = s->engine;
    ws_exchange_cancel(e, &c->x);
    if (c->session != WS_NO_HANDLE) (void)e->platform.tls->session_close(e->platform.ctx, c->session);
    (void)e->platform.net->close(e->platform.ctx, c->sock);
    ws_sv_count_open(s, -1);
    switch (end) {
    case WS_END_SILENT: case WS_END_GONE: ++s->stats.gone; break;
    case WS_END_TIMEOUT: ++s->stats.timeouts; break;
    case WS_END_FAILED: ++s->stats.failed; break;
    case WS_END_TLS: ++s->stats.tls_refused; break;
    default: break;
    }
    if (s->done) {
        ws_conn_result r;
        r.number = c->number;
        r.status = c->status;
        r.result = c->result;
        r.end = end;
        r.busy = c->busy;
        r.secure = c->secure;
        r.body = c->body;
        r.elapsed_ms = ws_sv_now(s) - c->opened_ms;
        s->done(s->done_ctx, &r);
    }
    uint8_t* buf = c->buf;
    const uint32_t cap = c->cap;
    const uint8_t busy = c->busy;
    ws_sv_zero(c, sizeof *c);
    c->sock = c->session = WS_NO_HANDLE;
    c->buf = buf;
    c->cap = cap;
    c->busy = busy;
    c->x.job = WS_NO_HANDLE;
}

int32_t ws_server_start(ws_server* s, ws_engine* e, ws_conn_done_fn done, void* done_ctx) {
    if (!s || !e) return WS_E_INVALID;
    if (e->state != WS_STATE_RUNNING ||
        (e->http_listener == WS_NO_HANDLE && e->https_listener == WS_NO_HANDLE) ||
        (e->https_listener != WS_NO_HANDLE && (!e->platform.tls || e->credentials == WS_NO_HANDLE)))
        return WS_E_STATE;
    const ws_config* cfg = &e->config;
    const uint32_t slots = cfg->max_connections;
    if (slots == 0 || slots > WS_MAX_CONNECTIONS_MAX) return WS_E_RANGE;
    /* each pool connection takes its buffer from the engine's arena */
    const uint32_t stride = cfg->buffer_bytes + cfg->header_bytes_max;
    if (!e->platform.arena || e->platform.arena_size < slots * stride) return WS_E_MEMORY;
    ws_sv_zero(s, sizeof *s);
    s->engine = e;
    s->slots = slots;
    s->done = done;
    s->done_ctx = done_ctx;
    for (uint32_t i = 0; i <= slots; ++i) {
        ws_conn* c = &s->conns[i];
        c->sock = c->session = WS_NO_HANDLE;
        c->x.job = WS_NO_HANDLE;
        if (i < slots) {
            c->buf = (uint8_t*)e->platform.arena + i * stride;
            c->cap = cfg->buffer_bytes;
        } else {
            c->busy = 1;
            c->buf = s->busy_buf;
            c->cap = sizeof s->busy_buf;
        }
    }
    e->connections = 0;
    s->running = 1;
    return WS_OK;
}

int ws_server_running(const ws_server* s) {
    return s && s->running;
}

/* The response to a finished read: the routed exchange's head, or the error
 * for what the parser found. 0 when there is nothing to answer. */
static int ws_sv_respond(ws_server* s, ws_conn* c, int32_t parsed) {
    ws_engine* e = s->engine;
    int64_t utc = 0;
    const int has_date = e->platform.clock->utc_seconds &&
                         e->platform.clock->utc_seconds(e->platform.ctx, &utc) == WS_OK;
    int32_t head;
    uint16_t status;
    if (parsed == WS_OK) parsed = ws_http_request(&c->parser, &s->request);
    c->result = parsed;
    if (parsed == WS_OK && c->busy) {
        status = 503;
        head = ws_http_write_error(503, c->parser.method, has_date, utc, (char*)c->buf, c->cap);
    } else if (parsed == WS_OK) {
        ws_exchange_begin(e, &s->request, &c->x);
        head = ws_http_exchange_head(&c->x, has_date, utc, (char*)c->buf, c->cap);
        c->result = c->x.result;
        status = c->x.result == WS_OK ? 200 : ws_http_status(c->x.result);
    } else {
        status = ws_http_request_status(parsed);
        if (!status) return 0;
        head = ws_http_write_error(status, c->parser.method, has_date, utc, (char*)c->buf, c->cap);
    }
    if (head <= 0) {                /* cannot happen with the buffer minimums */
        ws_exchange_cancel(e, &c->x);
        return 0;
    }
    const uint64_t now = ws_sv_now(s);
    c->status = status;
    c->len = c->head_left = (uint32_t)head;
    c->off = 0;
    c->phase = WS_C_SENDING;
    c->progress_ms = now;
    /* the overall limit: the stall time plus a second per MIN_RATE bytes */
    const uint64_t body = c->x.state == WS_X_STREAMING ? c->x.head.content_length : 0;
    c->send_deadline_ms = now + e->config.send_timeout_ms + ((body >> WS_SERVER_MIN_RATE_SHIFT) + 1u) * 1000u;
    ++s->stats.responses;
    if (c->busy) ++s->stats.busy;
    if (status < 300) ++s->stats.status_2xx;
    else if (status < 500) ++s->stats.status_4xx;
    else ++s->stats.status_5xx;
    if (status == 408) ++s->stats.timeouts;
    return 1;
}

/* One step of a reading connection: 1 progress, 0 waiting, -1 ended. */
static int ws_sv_read_step(ws_server* s, ws_conn* c) {
    if (ws_sv_now(s) >= c->read_deadline_ms) {
        /* 408 (the busy slot: after its shorter wait) */
        if (!ws_sv_respond(s, c, ws_http_expire(&c->parser))) { ws_sv_end(s, c, WS_END_SILENT); return -1; }
        return 1;
    }
    uint32_t got = 0;
    const int32_t n = ws_sv_recv(s, c, c->buf, c->cap, &got);
    if (n == WS_E_AGAIN) return 0;
    if (n != WS_OK) { ws_sv_end(s, c, WS_END_SILENT); return -1; }
    int32_t r;
    if (got == 0) {
        r = ws_http_end_of_input(&c->parser);
    } else {
        uint32_t used = 0;
        r = ws_http_feed(&c->parser, c->buf, got, &used);   /* bytes past the request are dropped */
        if (r == WS_E_AGAIN) return 1;
    }
    if (!ws_sv_respond(s, c, r)) { ws_sv_end(s, c, WS_END_SILENT); return -1; }
    return 1;
}

/* One step of a responding connection: 1 progress, 0 waiting, -1 ended. */
static int ws_sv_send_step(ws_server* s, ws_conn* c) {
    ws_engine* e = s->engine;
    const uint64_t now = ws_sv_now(s);
    if (now - c->progress_ms > e->config.send_timeout_ms || now > c->send_deadline_ms) {
        ws_sv_end(s, c, WS_END_TIMEOUT);
        return -1;
    }
    if (c->off < c->len) {
        uint32_t sent = 0;
        const int32_t r = ws_sv_send(s, c, c->buf + c->off, c->len - c->off, &sent);
        if (r == WS_E_AGAIN) return 0;
        if (r != WS_OK || sent == 0 || sent > c->len - c->off) { ws_sv_end(s, c, WS_END_GONE); return -1; }
        c->off += sent;
        c->progress_ms = now;
        /* the head first, then body bytes */
        const uint32_t of_head = sent < c->head_left ? sent : c->head_left;
        c->head_left -= of_head;
        c->body += sent - of_head;
        s->stats.body_bytes += sent - of_head;
        if (c->off == c->len) c->len = c->off = 0;
        return 1;
    }
    if (c->x.state == WS_X_STREAMING) {
        uint32_t got = 0;
        const int32_t r = ws_exchange_read(e, &c->x, c->buf, c->cap, &got);
        if (r == WS_E_AGAIN) return 0;
        if (r != WS_OK) {
            c->result = r;
            ws_sv_end(s, c, r == WS_E_TIMEOUT ? WS_END_TIMEOUT : WS_END_FAILED);
            return -1;
        }
        if (got) {
            c->len = got;
            c->off = 0;
            c->progress_ms = now;
            return 1;
        }
    }
    if (c->secure) {                /* the whole response went out: close_notify, then close */
        c->phase = WS_C_CLOSING;
        c->progress_ms = now;
        return 1;
    }
    ws_sv_end(s, c, WS_END_DONE);
    return -1;
}

/* One step of a TLS handshake: 1 progress, 0 waiting, -1 ended. It shares
 * the request's deadline; a refusal or a timeout closes without an answer. */
static int ws_sv_handshake_step(ws_server* s, ws_conn* c) {
    ws_engine* e = s->engine;
    const uint64_t now = ws_sv_now(s);
    if (now >= c->read_deadline_ms) {
        c->result = WS_E_TIMEOUT;
        ws_sv_end(s, c, WS_END_TLS);
        return -1;
    }
    const int32_t r = e->platform.tls->handshake(e->platform.ctx, c->session);
    if (r == WS_E_AGAIN) return 0;
    if (r != WS_OK) {
        c->result = r;
        ws_sv_end(s, c, WS_END_TLS);
        return -1;
    }
    ++s->stats.tls_handshakes;
    c->phase = WS_C_READING;
    if (c->busy) c->read_deadline_ms = now + WS_SERVER_BUSY_MS;
    return 1;
}

/* close_notify after a complete response: the response counts as done
 * whether or not the alert gets out in time. */
static int ws_sv_close_step(ws_server* s, ws_conn* c) {
    ws_engine* e = s->engine;
    const int32_t r = e->platform.tls->shutdown(e->platform.ctx, c->session);
    if (r == WS_E_AGAIN && ws_sv_now(s) - c->progress_ms < WS_SERVER_CLOSE_MS) return 0;
    ws_sv_end(s, c, WS_END_DONE);
    return -1;
}

/* A connection from one listener into the free slot, if one is waiting:
 * 1 taken, 0 none waiting, -1 the listener failed. */
static int ws_sv_take(ws_server* s, ws_conn* slot, ws_handle listener, uint8_t secure, uint32_t* progress) {
    ws_engine* e = s->engine;
    ws_handle h = WS_NO_HANDLE;
    const int32_t r = e->platform.net->accept(e->platform.ctx, listener, &h, 0, 0);
    if (r == WS_E_AGAIN || r == WS_E_FULL) return 0;
    if (r != WS_OK || h < 0) {
        s->accept_failed = 1;
        s->listener_error = r ? r : WS_E_ADAPTER;
        return -1;
    }
    const uint64_t now = ws_sv_now(s);
    ws_http_limits limits;
    ws_http_limits_from(&e->config, &limits);
    slot->sock = h;
    slot->secure = secure;
    slot->session = WS_NO_HANDLE;
    slot->phase = secure ? WS_C_HANDSHAKE : WS_C_READING;
    slot->number = ++s->stats.accepted;
    slot->opened_ms = now;
    /* HTTPS: the handshake and the request share the request's time (the
     * busy slot's shorter wait starts once the handshake is done) */
    slot->read_deadline_ms = now + (slot->busy && !secure ? WS_SERVER_BUSY_MS : e->config.header_timeout_ms);
    slot->status = 0;
    slot->body = 0;
    slot->len = slot->off = slot->head_left = 0;
    ws_http_begin(&slot->parser, &limits, secure);
    ws_sv_count_open(s, 1);
    ++*progress;
    if (secure) {
        ws_handle session = WS_NO_HANDLE;
        const int32_t t = e->platform.tls->session_open(e->platform.ctx, e->credentials, h, &session);
        if (t != WS_OK || session < 0) {
            slot->result = t ? t : WS_E_ADAPTER;
            ws_sv_end(s, slot, WS_END_TLS);
            return 1;
        }
        slot->session = session;
    }
    return 1;
}

static void ws_sv_accept(ws_server* s, uint32_t* progress) {
    ws_engine* e = s->engine;
    if (s->accept_failed || (s->accept_limit && s->stats.accepted >= s->accept_limit)) return;
    ws_conn* slot = 0;
    for (uint32_t i = 0; i <= s->slots; ++i)
        if (s->conns[i].phase == WS_C_FREE) { slot = &s->conns[i]; break; }
    if (!slot) return;              /* all busy: the kernel's backlog holds the rest */
    /* both listeners open: they take turns, so neither starves the other */
    const uint8_t first = e->http_listener == WS_NO_HANDLE ? 1 : e->https_listener == WS_NO_HANDLE ? 0 : s->accept_turn;
    for (uint8_t k = 0; k < 2; ++k) {
        const uint8_t secure = (uint8_t)(first ^ k);
        const ws_handle listener = secure ? e->https_listener : e->http_listener;
        if (listener == WS_NO_HANDLE) continue;
        const int r = ws_sv_take(s, slot, listener, secure, progress);
        if (r < 0) return;
        if (r > 0) { s->accept_turn = (uint8_t)!secure; return; }
    }
}

uint32_t ws_server_poll(ws_server* s) {
    if (!s || !s->running) return 0;
    ws_engine* e = s->engine;
    if (e->state != WS_STATE_RUNNING ||
        (e->platform.stop_requested && e->platform.stop_requested(e->platform.ctx))) {
        ws_server_stop(s);
        return 0;
    }
    uint32_t progress = 0;
    ws_sv_accept(s, &progress);
    const uint32_t count = s->slots + 1;
    for (uint32_t k = 0; k < count; ++k) {
        ws_conn* c = &s->conns[(s->next + k) % count];
        for (uint32_t step = 0; step < WS_SERVER_STEPS && c->phase != WS_C_FREE; ++step) {
            const int r = c->phase == WS_C_READING ? ws_sv_read_step(s, c)
                        : c->phase == WS_C_SENDING ? ws_sv_send_step(s, c)
                        : c->phase == WS_C_HANDSHAKE ? ws_sv_handshake_step(s, c)
                        : ws_sv_close_step(s, c);
            if (r != 0) ++progress;
            if (r <= 0) break;
        }
    }
    s->next = (s->next + 1) % count;
    return progress;
}

void ws_server_stop(ws_server* s) {
    if (!s || !s->engine) return;
    for (uint32_t i = 0; i <= s->slots && i < WS_SERVER_SLOTS; ++i)
        if (s->conns[i].phase != WS_C_FREE) ws_sv_end(s, &s->conns[i], WS_END_STOPPED);
    if (s->engine->state == WS_STATE_RUNNING) ws_engine_stop(s->engine);
    s->engine->connections = 0;
    s->running = 0;
}
