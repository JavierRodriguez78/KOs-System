/* Web server engine: state, handler registry, start/stop with rollback,
 * status record. See ws_engine.h. Freestanding, adapters only. */
#include "ws_engine.h"

static void ws_e_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

static void ws_e_copy(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    while (n--) *d++ = *s++;
}

static size_t ws_e_len(const char* s, size_t cap) {
    size_t n = 0;
    while (n < cap && s[n]) ++n;
    return n;
}

static int ws_e_same(const char* a, const char* b, size_t cap) {
    for (size_t i = 0; i < cap; ++i) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

static void ws_event(ws_engine* e, uint8_t level, int32_t code, const char* message) {
    if (e->platform.log && e->platform.log->event)
        e->platform.log->event(e->platform.ctx, level, code, message);
}

static int32_t ws_fail(ws_engine* e, int32_t code, uint8_t field) {
    e->last_error = code;
    e->last_field = field;
    return code;
}

int32_t ws_engine_init(ws_engine* e, const ws_platform* p) {
    if (!e || !p) return WS_E_INVALID;
    if (p->abi != WS_PLATFORM_ABI) return WS_E_VERSION;
    if (!p->net || !p->net->listen || !p->net->accept || !p->net->recv || !p->net->send || !p->net->close ||
        !p->fs || !p->fs->open_root || !p->fs->open || !p->fs->size || !p->fs->read || !p->fs->close ||
        !p->clock || !p->clock->monotonic_ms || !p->clock->utc_seconds ||
        !p->entropy || !p->entropy->fill)
        return WS_E_ADAPTER;
    if (p->tls && (!p->tls->open_credentials || !p->tls->close || !p->tls->session_open ||
                   !p->tls->handshake || !p->tls->recv || !p->tls->send || !p->tls->shutdown ||
                   !p->tls->session_close)) return WS_E_ADAPTER;
    if (!p->arena && p->arena_size) return WS_E_INVALID;
    ws_e_zero(e, sizeof *e);
    e->platform = *p;
    e->state = WS_STATE_STOPPED;
    e->root = e->credentials = e->http_listener = e->https_listener = WS_NO_HANDLE;
    ws_config_defaults(&e->config);
    return WS_OK;
}

static int ws_find_handler(const ws_engine* e, const char* id) {
    for (uint32_t i = 0; i < e->handler_count; ++i)
        if (ws_e_same(e->handlers[i].id, id, WS_HANDLER_ID_MAX + 1)) return (int)i;
    return -1;
}

static int ws_id_char(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }

int32_t ws_engine_register_handler(ws_engine* e, const ws_handler* h) {
    if (!e || !h) return WS_E_INVALID;
    if (e->state != WS_STATE_STOPPED) return WS_E_STATE;
    if (h->api != WS_HANDLER_API) return WS_E_VERSION;
    const size_t n = ws_e_len(h->id, sizeof h->id);
    if (n == 0 || n == sizeof h->id) return WS_E_HANDLER;
    for (size_t i = 0; i < n; ++i)
        if (!ws_id_char(h->id[i])) return WS_E_HANDLER;
    if (h->kind != WS_HANDLER_STATIC && h->kind != WS_HANDLER_DYNAMIC) return WS_E_HANDLER;
    if (!h->ops || !h->ops->open || !h->ops->read || !h->ops->cancel || !h->ops->close) return WS_E_HANDLER;
    if (h->ext_count == 0 || h->ext_count > WS_HANDLER_EXTS) return WS_E_HANDLER;
    for (uint8_t k = 0; k < h->ext_count; ++k) {
        if (!ws_extension_valid(h->ext[k])) return WS_E_HANDLER;
        for (uint8_t j = 0; j < k; ++j)
            if (ws_e_same(h->ext[j], h->ext[k], WS_EXT_MAX + 1)) return WS_E_HANDLER;
        /* a static handler would send the file itself: never for code */
        if (h->kind == WS_HANDLER_STATIC && ws_is_code_extension(h->ext[k])) return WS_E_HANDLER;
    }
    if (ws_find_handler(e, h->id) >= 0) return WS_E_DUPLICATE;
    if (e->handler_count == WS_HANDLERS_MAX) return WS_E_FULL;
    ws_handler* slot = &e->handlers[e->handler_count++];
    ws_e_zero(slot, sizeof *slot);
    slot->api = h->api;
    slot->kind = h->kind;
    slot->ext_count = h->ext_count;
    ws_e_copy(slot->id, h->id, n);
    for (uint8_t k = 0; k < h->ext_count; ++k)
        ws_e_copy(slot->ext[k], h->ext[k], ws_e_len(h->ext[k], WS_EXT_MAX + 1));
    slot->ops = h->ops;
    slot->ctx = h->ctx;
    return WS_OK;
}

void ws_engine_handler_env(const ws_engine* e, uint8_t handler, ws_handler_env* env) {
    ws_e_zero(env, sizeof *env);
    env->platform_ctx = e->platform.ctx;
    env->root = WS_NO_HANDLE;
    env->file_bytes_max = e->config.file_bytes_max;
    if (handler < e->handler_count && e->handlers[handler].kind == WS_HANDLER_STATIC) {
        env->fs = e->platform.fs;
        env->root = e->root;
    }
}

/* Every enabled handler registered, and every route's extensions declared
 * by its handler. Fills the route -> registry map. */
static int32_t ws_bind(const ws_engine* e, const ws_config* c, uint8_t map[WS_ROUTES_MAX], uint8_t* field) {
    for (uint8_t i = 0; i < c->handler_count; ++i)
        if (ws_find_handler(e, c->handlers[i]) < 0) { *field = WS_F_HANDLERS; return WS_E_HANDLER; }
    for (uint8_t i = 0; i < c->route_count; ++i) {
        const ws_route* r = &c->routes[i];
        const int h = ws_find_handler(e, r->handler);
        if (h < 0) { *field = WS_F_ROUTE; return WS_E_HANDLER; }
        for (uint8_t k = 0; k < r->ext_count; ++k) {
            int declared = 0;
            for (uint8_t j = 0; j < e->handlers[h].ext_count; ++j)
                if (ws_e_same(e->handlers[h].ext[j], r->ext[k], WS_EXT_MAX + 1)) declared = 1;
            if (!declared) { *field = WS_F_ROUTE; return WS_E_HANDLER; }
        }
        map[i] = (uint8_t)h;
    }
    return WS_OK;
}

int32_t ws_engine_set_config(ws_engine* e, const ws_config* c, ws_diag* d) {
    if (!e || !c) return WS_E_INVALID;
    if (e->state != WS_STATE_STOPPED) {
        if (d) { d->code = WS_E_STATE; d->field = WS_F_NONE; d->line = 0; }
        return WS_E_STATE;
    }
    int32_t r = ws_config_validate(c, d);
    if (r) return r;
    uint8_t map[WS_ROUTES_MAX] = { 0 }, field = WS_F_NONE;
    r = ws_bind(e, c, map, &field);
    if (r) {
        if (d) { d->code = r; d->field = field; d->line = 0; }
        return r;
    }
    e->config = *c;
    ws_e_copy(e->route_handler, map, sizeof map);
    ++e->generation;
    return WS_OK;
}

int32_t ws_engine_load_text(ws_engine* e, const char* text, size_t length, ws_diag* d) {
    if (!e) return WS_E_INVALID;
    if (e->state != WS_STATE_STOPPED) {
        if (d) { d->code = WS_E_STATE; d->field = WS_F_NONE; d->line = 0; }
        return WS_E_STATE;
    }
    ws_config c;
    int32_t r = ws_config_parse(text, length, &c, d);
    if (r) return r;
    return ws_engine_set_config(e, &c, d);
}

/* Releases everything held, newest first. Returns the first failure. */
static int32_t ws_release(ws_engine* e) {
    const ws_platform* p = &e->platform;
    int32_t first = WS_OK, r;
    if (e->https_listener != WS_NO_HANDLE) {
        r = p->net->close(p->ctx, e->https_listener);
        if (r && !first) first = r;
        e->https_listener = WS_NO_HANDLE;
    }
    if (e->http_listener != WS_NO_HANDLE) {
        r = p->net->close(p->ctx, e->http_listener);
        if (r && !first) first = r;
        e->http_listener = WS_NO_HANDLE;
    }
    if (e->credentials != WS_NO_HANDLE) {
        r = p->tls->close(p->ctx, e->credentials);
        if (r && !first) first = r;
        e->credentials = WS_NO_HANDLE;
    }
    if (e->root != WS_NO_HANDLE) {
        r = p->fs->close(p->ctx, e->root);
        if (r && !first) first = r;
        e->root = WS_NO_HANDLE;
    }
    return first;
}

/* An adapter success must come with a handle, and an adapter failure must be
 * a negative result: anything else is treated as an adapter fault. */
static int32_t ws_checked(int32_t r, ws_handle h) {
    if (r > 0) return WS_E_ADAPTER;
    if (r == WS_OK && h < 0) return WS_E_ADAPTER;
    return r;
}

static int32_t ws_start_fail(ws_engine* e, int32_t code, uint8_t field) {
    ws_release(e);
    ++e->failed_starts;
    ws_event(e, WS_LOG_ERROR, code, "start failed; nothing left open");
    return ws_fail(e, code, field);
}

int32_t ws_engine_start(ws_engine* e) {
    if (!e) return WS_E_INVALID;
    if (e->state != WS_STATE_STOPPED) return WS_E_STATE;
    const ws_config* c = &e->config;
    const ws_platform* p = &e->platform;
    if (!c->http_enabled && !c->https_enabled) return ws_fail(e, WS_E_NOTHING, WS_F_HTTP);
    if (!c->root[0]) return ws_fail(e, WS_E_NO_ROOT, WS_F_ROOT);
    uint8_t map[WS_ROUTES_MAX] = { 0 }, field = WS_F_NONE;
    const int32_t bound = ws_bind(e, c, map, &field);
    if (bound) return ws_fail(e, bound, field);
    ws_e_copy(e->route_handler, map, sizeof map);
    if (c->https_enabled && !p->tls) return ws_fail(e, WS_E_TLS, WS_F_HTTPS);
    if (p->arena_size < ws_config_memory(c)) return ws_fail(e, WS_E_MEMORY, WS_F_MAX_CONNECTIONS);

    ws_handle h = WS_NO_HANDLE;
    int32_t r = p->fs->open_root(p->ctx, c->root, (uint32_t)ws_e_len(c->root, sizeof c->root), &h);
    r = ws_checked(r, h);
    if (r) return ws_start_fail(e, r, WS_F_ROOT);
    e->root = h;

    if (c->https_enabled) {
        h = WS_NO_HANDLE;
        r = p->tls->open_credentials(p->ctx, c->certificate,
                                     (uint32_t)ws_e_len(c->certificate, sizeof c->certificate), &h);
        r = ws_checked(r, h);
        if (r) return ws_start_fail(e, r, WS_F_CERTIFICATE);
        e->credentials = h;
    }
    if (c->http_enabled) {
        h = WS_NO_HANDLE;
        r = p->net->listen(p->ctx, c->listen_addr, c->http_port, c->max_connections, &h);
        r = ws_checked(r, h);
        if (r) return ws_start_fail(e, r, WS_F_HTTP_PORT);
        e->http_listener = h;
    }
    if (c->https_enabled) {
        h = WS_NO_HANDLE;
        r = p->net->listen(p->ctx, c->listen_addr, c->https_port, c->max_connections, &h);
        r = ws_checked(r, h);
        if (r) return ws_start_fail(e, r, WS_F_HTTPS_PORT);
        e->https_listener = h;
    }
    ws_e_zero(p->arena, ws_config_memory(c));
    e->state = WS_STATE_RUNNING;
    e->started_ms = p->clock->monotonic_ms(p->ctx);
    e->last_error = WS_OK;
    e->last_field = WS_F_NONE;
    ++e->starts;
    ws_event(e, WS_LOG_INFO, WS_OK, c->expose == WS_EXPOSE_LOOPBACK ? "started on loopback"
                                                                     : "started beyond loopback");
    return WS_OK;
}

int32_t ws_engine_reload_credentials(ws_engine* e) {
    if (!e) return WS_E_INVALID;
    if (e->state != WS_STATE_RUNNING || !e->config.https_enabled || e->credentials == WS_NO_HANDLE)
        return WS_E_STATE;
    const ws_config* c = &e->config;
    const ws_platform* p = &e->platform;
    ws_handle h = WS_NO_HANDLE;
    int32_t r = p->tls->open_credentials(p->ctx, c->certificate,
                                         (uint32_t)ws_e_len(c->certificate, sizeof c->certificate), &h);
    r = ws_checked(r, h);
    if (r) {
        ws_event(e, WS_LOG_WARN, r, "new certificate refused; the old one stays");
        return r;
    }
    const ws_handle old = e->credentials;
    e->credentials = h;
    r = p->tls->close(p->ctx, old);
    ws_event(e, WS_LOG_INFO, WS_OK, "certificate reloaded");
    return r > 0 ? WS_E_ADAPTER : r;
}

int32_t ws_engine_stop(ws_engine* e) {
    if (!e) return WS_E_INVALID;
    if (e->state == WS_STATE_STOPPED) return WS_OK;
    const int32_t r = ws_release(e);
    if (e->platform.arena) ws_e_zero(e->platform.arena, ws_config_memory(&e->config));
    e->state = WS_STATE_STOPPED;
    e->connections = 0;
    ++e->stops;
    if (r) {
        ws_fail(e, r, WS_F_NONE);
        ws_event(e, WS_LOG_WARN, r, "stopped; a handle failed to close");
    } else {
        ws_event(e, WS_LOG_INFO, WS_OK, "stopped");
    }
    return r;
}

uint8_t ws_engine_poll(ws_engine* e) {
    if (!e) return WS_STATE_STOPPED;
    if (e->state == WS_STATE_RUNNING && e->platform.stop_requested &&
        e->platform.stop_requested(e->platform.ctx))
        ws_engine_stop(e);
    return e->state;
}

void ws_engine_status(const ws_engine* e, ws_status* s) {
    ws_e_zero(s, sizeof *s);
    s->state = e->state;
    s->last_error = e->last_error;
    s->last_field = e->last_field;
    s->generation = e->generation;
    s->listen_addr = e->config.listen_addr;
    s->expose = e->config.expose;
    s->http_listening = e->http_listener != WS_NO_HANDLE;
    s->https_listening = e->https_listener != WS_NO_HANDLE;
    s->http_port = e->config.http_port;
    s->https_port = e->config.https_port;
    s->connections = e->connections;
    if (e->state == WS_STATE_RUNNING) {
        const uint64_t now = e->platform.clock->monotonic_ms(e->platform.ctx);
        s->uptime_ms = now >= e->started_ms ? now - e->started_ms : 0;
    }
    s->starts = e->starts;
    s->failed_starts = e->failed_starts;
    s->stops = e->stops;
}

/* Status record, little endian:
 *  0 "KWSS"  4 u16 version  6 u16 size
 *  8 state  9 last field  10 expose  11 http listening  12 https listening  13..15 zero
 * 16 i32 last error  20 u32 generation  24 u32 address  28 u16 http port  30 u16 https port
 * 32 u32 connections  36 u64 uptime ms  44 u32 starts  48 u32 failed starts  52 u32 stops */
#define WS_STATUS_VERSION 1u
_Static_assert(52 + 4 == WS_STATUS_WIRE_SIZE, "status record layout");

static void ws_put16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void ws_put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t ws_get16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t ws_get32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void ws_status_encode(const ws_status* s, uint8_t out[WS_STATUS_WIRE_SIZE]) {
    ws_e_zero(out, WS_STATUS_WIRE_SIZE);
    out[0] = 'K'; out[1] = 'W'; out[2] = 'S'; out[3] = 'S';
    ws_put16(out + 4, WS_STATUS_VERSION);
    ws_put16(out + 6, WS_STATUS_WIRE_SIZE);
    out[8] = s->state;
    out[9] = s->last_field;
    out[10] = s->expose;
    out[11] = s->http_listening;
    out[12] = s->https_listening;
    ws_put32(out + 16, (uint32_t)s->last_error);
    ws_put32(out + 20, s->generation);
    ws_put32(out + 24, s->listen_addr);
    ws_put16(out + 28, s->http_port);
    ws_put16(out + 30, s->https_port);
    ws_put32(out + 32, s->connections);
    ws_put32(out + 36, (uint32_t)s->uptime_ms);
    ws_put32(out + 40, (uint32_t)(s->uptime_ms >> 32));
    ws_put32(out + 44, s->starts);
    ws_put32(out + 48, s->failed_starts);
    ws_put32(out + 52, s->stops);
}

int32_t ws_status_decode(const uint8_t* in, size_t length, ws_status* out) {
    if (!in || !out) return WS_E_INVALID;
    if (length < 8 || in[0] != 'K' || in[1] != 'W' || in[2] != 'S' || in[3] != 'S') return WS_E_FORMAT;
    if (ws_get16(in + 4) != WS_STATUS_VERSION) return WS_E_VERSION;
    if (ws_get16(in + 6) != WS_STATUS_WIRE_SIZE || length != WS_STATUS_WIRE_SIZE) return WS_E_FORMAT;
    if (in[13] || in[14] || in[15]) return WS_E_FORMAT;
    if (in[8] > WS_STATE_RUNNING || in[9] >= WS_F_COUNT || in[10] > WS_EXPOSE_ALL || in[11] > 1 || in[12] > 1)
        return WS_E_FORMAT;
    ws_status s;
    ws_e_zero(&s, sizeof s);
    s.state = in[8];
    s.last_field = in[9];
    s.expose = in[10];
    s.http_listening = in[11];
    s.https_listening = in[12];
    s.last_error = (int32_t)ws_get32(in + 16);
    s.generation = ws_get32(in + 20);
    s.listen_addr = ws_get32(in + 24);
    s.http_port = ws_get16(in + 28);
    s.https_port = ws_get16(in + 30);
    s.connections = ws_get32(in + 32);
    s.uptime_ms = (uint64_t)ws_get32(in + 36) | ((uint64_t)ws_get32(in + 40) << 32);
    s.starts = ws_get32(in + 44);
    s.failed_starts = ws_get32(in + 48);
    s.stops = ws_get32(in + 52);
    *out = s;
    return WS_OK;
}
