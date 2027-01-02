/* KOs socket adapter of the web server engine (#615); see ws_kos_net.h. */
#include "ws_kos_net.h"

int32_t ws_kos_error(int32_t status) {
    if (status >= 0) return status;
    switch (status) {
    case KOS_SC_E_AGAIN: return WS_E_AGAIN;
    case KOS_SC_E_TIMEOUT: return WS_E_TIMEOUT;
    case KOS_SC_E_CANCELLED: return WS_E_CANCELLED;
    case KOS_SC_E_ACCESS: return WS_E_DENIED;
    case KOS_SC_E_EXISTS: return WS_E_IN_USE;
    case KOS_SC_E_UNAVAILABLE: return WS_E_ADDRESS;
    case KOS_SC_E_ARGUMENT: case KOS_SC_E_HANDLE: case KOS_SC_E_ADDRESS: return WS_E_INVALID;
    case KOS_SC_E_CAPACITY: return WS_E_FULL;
    case KOS_SC_E_MEMORY: return WS_E_MEMORY;
    case KOS_SC_E_OPERATION: case KOS_SC_E_VERSION: return WS_E_ADAPTER;
    default: return WS_E_IO;
    }
}

void ws_kos_net_init(ws_kos_net* net, const ws_kos_sys* sys) {
    uint8_t* p = (uint8_t*)net;
    for (uint32_t i = 0; i < sizeof(*net); ++i) p[i] = 0;
    net->sys = sys;
}

static ws_kos_conn* ws_kos_at(ws_kos_net* net, ws_handle h, uint8_t kind) {
    if (h < 0 || h >= WS_KOS_HANDLES) return 0;
    ws_kos_conn* c = &net->conns[h];
    return c->kind == kind && c->kernel > 0 ? c : 0;
}

static int32_t ws_kos_slot(ws_kos_net* net) {
    for (int32_t i = 0; i < WS_KOS_HANDLES; ++i)
        if (net->conns[i].kind == WS_KOS_FREE) return i;
    return -1;
}

static void ws_kos_take(ws_kos_net* net, int32_t slot, int32_t kernel, uint8_t kind) {
    ws_kos_conn* c = &net->conns[slot];
    c->kernel = kernel;
    c->kind = kind;
    c->flight = WS_KOS_IDLE;
    c->eof = 0;
    c->have = c->offset = c->writing = 0;
}

static void ws_kos_free(ws_kos_conn* c) {
    c->kernel = 0;
    c->kind = WS_KOS_FREE;
    c->flight = WS_KOS_IDLE;
    c->eof = 0;
    c->have = c->offset = c->writing = 0;
}

/* The answer to the handle's queued operation, waiting up to WS_KOS_WAIT_MS:
 * KOS_SC_OK with net->reply filled, or the POLL error. */
static int32_t ws_kos_wait(ws_kos_net* net, int32_t kernel) {
    for (uint32_t waited = 0;; waited += WS_KOS_STEP_MS) {
        const int32_t polled = net->sys->poll((uint32_t)kernel, &net->reply);
        if (polled != KOS_SC_E_AGAIN) return polled;
        if (waited >= WS_KOS_WAIT_MS) return KOS_SC_E_TIMEOUT;
        net->sys->sleep_ms(WS_KOS_STEP_MS);
    }
}

static int32_t ws_kos_listen(void* ctx, uint32_t addr, uint16_t port, uint32_t backlog, ws_handle* out) {
    ws_kos_net* net = (ws_kos_net*)ctx;
    (void)backlog;          /* the kernel's own bound (tcp_server::Backlog) */
    if (!out || !port) return WS_E_INVALID;
    const int32_t slot = ws_kos_slot(net);
    if (slot < 0) return WS_E_FULL;
    const int32_t pending = net->sys->listen(addr, port);
    if (pending <= 0) return ws_kos_error(pending ? pending : KOS_SC_E_IO);
    /* A positive handle only queues the request: the bind result follows */
    const int32_t polled = ws_kos_wait(net, pending);
    if (polled != KOS_SC_OK) {
        (void)net->sys->cancel((uint32_t)pending);
        return ws_kos_error(polled);
    }
    if (net->reply.result < 0) return ws_kos_error(net->reply.result);
    ws_kos_take(net, slot, pending, WS_KOS_LISTENER);
    *out = slot;
    return WS_OK;
}

static int32_t ws_kos_accept(void* ctx, ws_handle listener, ws_handle* out, uint32_t* peer_addr,
                             uint16_t* peer_port) {
    ws_kos_net* net = (ws_kos_net*)ctx;
    ws_kos_conn* l = ws_kos_at(net, listener, WS_KOS_LISTENER);
    if (!l || !out) return WS_E_INVALID;
    if (peer_addr) *peer_addr = 0;  /* not reported by this ABI yet */
    if (peer_port) *peer_port = 0;
    if (l->flight == WS_KOS_IDLE) {
        const int32_t submitted = net->sys->accept((uint32_t)l->kernel, WS_KOS_ACCEPT_MS);
        if (submitted != KOS_SC_OK) return ws_kos_error(submitted);
        l->flight = WS_KOS_ACCEPTING;
        return WS_E_AGAIN;
    }
    /* Reserve the table slot before taking the answer: the kernel hands
     * the new stream over only once POLL has copied it */
    const int32_t slot = ws_kos_slot(net);
    if (slot < 0) return WS_E_FULL;
    const int32_t polled = net->sys->poll((uint32_t)l->kernel, &net->reply);
    if (polled == KOS_SC_E_AGAIN) return WS_E_AGAIN;
    if (polled != KOS_SC_OK) { l->flight = WS_KOS_IDLE; return ws_kos_error(polled); }
    l->flight = WS_KOS_IDLE;
    if (net->reply.result == KOS_SC_E_TIMEOUT) return WS_E_AGAIN;   /* renewed next call */
    if (net->reply.result <= 0) return ws_kos_error(net->reply.result ? net->reply.result : KOS_SC_E_IO);
    ws_kos_take(net, slot, net->reply.result, WS_KOS_STREAM);
    *out = slot;
    return WS_OK;
}

/* Takes the stream's read answer when there is one. KOS_SC_OK when the
 * stream is idle again, KOS_SC_E_AGAIN while the read is still queued. */
static int32_t ws_kos_settle(ws_kos_net* net, ws_kos_conn* c) {
    if (c->flight != WS_KOS_READING) return KOS_SC_OK;
    const int32_t polled = net->sys->poll((uint32_t)c->kernel, &net->reply);
    if (polled == KOS_SC_E_AGAIN) return KOS_SC_E_AGAIN;
    c->flight = WS_KOS_IDLE;
    if (polled != KOS_SC_OK) return polled;
    const int32_t r = net->reply.result;
    if (r == KOS_SC_E_AGAIN || r == KOS_SC_E_TIMEOUT) return KOS_SC_OK;
    if (r < 0) return r;
    if (r == 0) { c->eof = 1; return KOS_SC_OK; }
    uint32_t n = net->reply.count;
    if (n > sizeof(c->buf)) n = sizeof(c->buf);
    for (uint32_t i = 0; i < n; ++i) c->buf[i] = net->reply.bytes[i];
    c->have = (uint16_t)n;
    c->offset = 0;
    return KOS_SC_OK;
}

static int32_t ws_kos_recv(void* ctx, ws_handle conn, void* buf, uint32_t cap, uint32_t* got) {
    ws_kos_net* net = (ws_kos_net*)ctx;
    ws_kos_conn* c = ws_kos_at(net, conn, WS_KOS_STREAM);
    if (!c || !buf || !cap || !got) return WS_E_INVALID;
    *got = 0;
    if (c->flight == WS_KOS_WRITING) return WS_E_AGAIN;    /* a send is waiting for its answer */
    const int32_t settled = ws_kos_settle(net, c);
    if (settled == KOS_SC_E_AGAIN) return WS_E_AGAIN;
    if (settled != KOS_SC_OK) return ws_kos_error(settled);
    if (c->have > c->offset) {
        uint32_t n = (uint32_t)(c->have - c->offset);
        if (n > cap) n = cap;
        const uint8_t* src = c->buf + c->offset;
        uint8_t* dst = (uint8_t*)buf;
        for (uint32_t i = 0; i < n; ++i) dst[i] = src[i];
        c->offset = (uint16_t)(c->offset + n);
        if (c->offset == c->have) c->have = c->offset = 0;
        *got = n;
        return WS_OK;
    }
    if (c->eof) return WS_OK;           /* *got = 0: end of stream */
    /* Nothing read ahead: ask for what is there now (no kernel wait, so a
     * send on this stream is never stuck behind a long read) */
    const int32_t submitted = net->sys->read((uint32_t)c->kernel, 0, sizeof(c->buf));
    if (submitted != KOS_SC_OK) return ws_kos_error(submitted);
    c->flight = WS_KOS_READING;
    return WS_E_AGAIN;
}

static int32_t ws_kos_send(void* ctx, ws_handle conn, const void* buf, uint32_t len, uint32_t* sent) {
    ws_kos_net* net = (ws_kos_net*)ctx;
    ws_kos_conn* c = ws_kos_at(net, conn, WS_KOS_STREAM);
    if (!c || !buf || !len || !sent) return WS_E_INVALID;
    *sent = 0;
    if (c->flight == WS_KOS_WRITING) {
        /* The answer to the write queued by an earlier call, whose bytes
         * the kernel copied then: these are the same bytes again */
        const int32_t polled = net->sys->poll((uint32_t)c->kernel, &net->reply);
        if (polled == KOS_SC_E_AGAIN) return WS_E_AGAIN;
        c->flight = WS_KOS_IDLE;
        if (polled != KOS_SC_OK) return ws_kos_error(polled);
        const int32_t r = net->reply.result;
        if (r == KOS_SC_E_AGAIN) return WS_E_AGAIN;     /* send buffer full: the next call retries */
        if (r <= 0) return ws_kos_error(r ? r : KOS_SC_E_IO);
        if ((uint32_t)r > c->writing || (uint32_t)r > len) return WS_E_IO;
        *sent = (uint32_t)r;
        return WS_OK;
    }
    /* One operation per handle: a queued read answers first (its bytes
     * stay for the next recv) */
    const int32_t settled = ws_kos_settle(net, c);
    if (settled == KOS_SC_E_AGAIN) return WS_E_AGAIN;
    if (settled != KOS_SC_OK) return ws_kos_error(settled);
    const uint32_t n = len < KOS_USER_TCP_MAX_BYTES ? len : KOS_USER_TCP_MAX_BYTES;
    const int32_t submitted = net->sys->write((uint32_t)c->kernel, buf, n);
    if (submitted != KOS_SC_OK) return ws_kos_error(submitted);
    /* Queued, not waited for: the TCP worker answers in its next round,
     * and meanwhile the caller serves its other connections */
    c->flight = WS_KOS_WRITING;
    c->writing = (uint16_t)n;
    return WS_E_AGAIN;
}

static int32_t ws_kos_close(void* ctx, ws_handle h) {
    ws_kos_net* net = (ws_kos_net*)ctx;
    if (h < 0 || h >= WS_KOS_HANDLES || net->conns[h].kind == WS_KOS_FREE) return WS_E_INVALID;
    ws_kos_conn* c = &net->conns[h];
    const int32_t kernel = c->kernel;
    int32_t orderly = 0;
    /* A stream with nothing queued and nothing unread ends with FIN; every
     * other case (a listener, a queued operation, unread data, no answer)
     * is revoked at once */
    if (c->kind == WS_KOS_STREAM && c->flight == WS_KOS_IDLE && c->have == c->offset &&
        net->sys->close((uint32_t)kernel) == KOS_SC_OK &&
        ws_kos_wait(net, kernel) == KOS_SC_OK && net->reply.result == KOS_SC_OK)
        orderly = 1;
    if (!orderly) (void)net->sys->cancel((uint32_t)kernel);
    ws_kos_free(c);
    return WS_OK;
}

int32_t ws_kos_connect(ws_kos_net* net, uint32_t address, uint16_t port, ws_handle* out) {
    if (!net || !out || !port) return WS_E_INVALID;
    const int32_t slot = ws_kos_slot(net);
    if (slot < 0) return WS_E_FULL;
    const int32_t pending = net->sys->connect(address, port, WS_KOS_CONNECT_MS);
    if (pending <= 0) return ws_kos_error(pending ? pending : KOS_SC_E_IO);
    const int32_t polled = ws_kos_wait(net, pending);
    if (polled != KOS_SC_OK) {
        (void)net->sys->cancel((uint32_t)pending);
        return ws_kos_error(polled);
    }
    if (net->reply.result < 0) return ws_kos_error(net->reply.result);
    ws_kos_take(net, slot, pending, WS_KOS_STREAM);
    *out = slot;
    return WS_OK;
}

const ws_net_ops ws_kos_net_ops = {
    ws_kos_listen, ws_kos_accept, ws_kos_recv, ws_kos_send, ws_kos_close
};
