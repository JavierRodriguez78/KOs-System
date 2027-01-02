/* Host test of the KOs socket adapter (#615, ws_kos_net.c) against a fake
 * kernel with the TCP mailbox's rules: one queued operation per handle,
 * answers that come only through POLL and a few polls later, accept answers
 * that carry the new stream's handle.
 *
 *   cc -std=c11 -Wall -Wextra -Werror -I kernel/include -I kernel/user/webserver \
 *      kernel/tests/webserver/test_ws_kos_net.c kernel/user/webserver/platform/ws_kos_net.c */
#include "platform/ws_kos_net.h"
#include <stdio.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); ++checks; \
    if (a_ != b_) { ++failures; printf("FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

/* ---- the fake kernel ---- */
enum { OP_NONE, OP_LISTEN, OP_CONNECT, OP_ACCEPT, OP_READ, OP_WRITE, OP_CLOSE };
typedef struct {
    int used, op, delay;            /* queued operation, polls before its answer */
    int32_t result;
    uint8_t bytes[KOS_USER_TCP_MAX_BYTES];
    uint32_t count;
    /* stream: bytes the peer sent, and what we wrote */
    uint8_t in[2048]; uint32_t in_len, in_off; int peer_fin;
    uint8_t out[2048]; uint32_t out_len;
    uint32_t write_cap;             /* accepted bytes per write (0 = all) */
    int cancelled, closed;
} fake_handle;
static fake_handle fk[32];
static int32_t next_handle;
static int32_t listen_error, listen_result, connect_result;
static int pending_connections;     /* connections waiting for accept */
static int accept_timeouts;         /* accepts answered with E_TIMEOUT first */
static int delay = 2;
static uint32_t slept;

static int32_t fk_new(void) { int32_t h = ++next_handle; memset(&fk[h], 0, sizeof(fk[h])); fk[h].used = 1; return h; }
static fake_handle* fk_at(uint32_t h) { return h > 0 && h < 32 && fk[h].used && !fk[h].cancelled ? &fk[h] : 0; }

static int32_t f_listen(uint32_t a, uint32_t p) {
    (void)a; (void)p;
    if (listen_error) return listen_error;
    int32_t h = fk_new();
    fk[h].op = OP_LISTEN; fk[h].delay = delay; fk[h].result = listen_result;
    return h;
}
static int32_t f_connect(uint32_t a, uint32_t p, uint32_t ms) {
    (void)p;
    if (a != 0x7f000001u) return KOS_SC_E_ACCESS;
    if (ms < 100 || ms > 5000) return KOS_SC_E_ARGUMENT;
    int32_t h = fk_new();
    fk[h].op = OP_CONNECT; fk[h].delay = delay; fk[h].result = connect_result;
    return h;
}
static int32_t f_accept(uint32_t l, uint32_t ms) {
    fake_handle* x = fk_at(l);
    if (!x || x->op != OP_NONE || ms < 100 || ms > 5000) return KOS_SC_E_HANDLE;
    x->op = OP_ACCEPT; x->delay = delay;
    return KOS_SC_OK;
}
static int32_t f_read(uint32_t s, uint32_t ms, uint32_t n) {
    fake_handle* x = fk_at(s);
    (void)ms;
    if (!x || x->op != OP_NONE || !n || n > KOS_USER_TCP_MAX_BYTES) return KOS_SC_E_HANDLE;
    x->op = OP_READ; x->delay = delay; x->count = n;
    return KOS_SC_OK;
}
static int32_t f_write(uint32_t s, const void* b, uint32_t n) {
    fake_handle* x = fk_at(s);
    if (!x || x->op != OP_NONE || !n || n > KOS_USER_TCP_MAX_BYTES) return KOS_SC_E_HANDLE;
    uint32_t take = x->write_cap && x->write_cap < n ? x->write_cap : n;
    memcpy(x->out + x->out_len, b, take);
    x->out_len += take;
    x->op = OP_WRITE; x->delay = delay; x->result = (int32_t)take;
    return KOS_SC_OK;
}
static int32_t f_close(uint32_t h) {
    fake_handle* x = fk_at(h);
    if (!x || x->op != OP_NONE) return KOS_SC_E_HANDLE;
    x->op = OP_CLOSE; x->delay = delay; x->result = x->in_off < x->in_len ? KOS_SC_E_AGAIN : KOS_SC_OK;
    return KOS_SC_OK;
}
static int32_t f_cancel(uint32_t h) {
    fake_handle* x = fk_at(h);
    if (!x) return KOS_SC_E_HANDLE;
    x->cancelled = 1;
    return KOS_SC_OK;
}
static int32_t f_poll(uint32_t h, kos_user_tcp_result_t* out) {
    fake_handle* x = fk_at(h);
    if (!x) return KOS_SC_E_HANDLE;
    if (x->op == OP_NONE) return KOS_SC_E_AGAIN;
    if (x->op == OP_ACCEPT && !pending_connections && !accept_timeouts) return KOS_SC_E_AGAIN;
    if (x->delay > 0) { --x->delay; return KOS_SC_E_AGAIN; }
    memset(out, 0, sizeof(*out));
    switch (x->op) {
    case OP_ACCEPT:
        if (accept_timeouts) { --accept_timeouts; out->result = KOS_SC_E_TIMEOUT; break; }
        --pending_connections;
        out->result = fk_new();
        break;
    case OP_READ: {
        uint32_t left = x->in_len - x->in_off, n = left < x->count ? left : x->count;
        if (n) { memcpy(out->bytes, x->in + x->in_off, n); x->in_off += n; out->result = (int32_t)n; out->count = n; }
        else out->result = x->peer_fin ? 0 : KOS_SC_E_AGAIN;
        break;
    }
    case OP_CLOSE:
        out->result = x->result;
        if (x->result == KOS_SC_OK) { x->closed = 1; x->used = 0; }
        break;
    default:
        out->result = x->result;
        if ((x->op == OP_LISTEN || x->op == OP_CONNECT) && x->result < 0) x->used = 0;
    }
    x->op = OP_NONE;
    return KOS_SC_OK;
}
static void f_sleep(uint32_t ms) { slept += ms; }

static const ws_kos_sys fake = { f_listen, f_connect, f_accept, f_read, f_write, f_poll, f_close, f_cancel, f_sleep };

static void reset(void) {
    memset(fk, 0, sizeof(fk));
    next_handle = 0; listen_error = listen_result = connect_result = 0;
    pending_connections = accept_timeouts = 0; delay = 2; slept = 0;
}

/* Accept with the engine's loop: call until it is not WS_E_AGAIN */
static int32_t accept_now(ws_kos_net* n, ws_handle l, ws_handle* s) {
    for (int i = 0; i < 50; ++i) {
        int32_t r = ws_kos_net_ops.accept(n, l, s, 0, 0);
        if (r != WS_E_AGAIN) return r;
    }
    return WS_E_AGAIN;
}
static int32_t recv_now(ws_kos_net* n, ws_handle s, void* b, uint32_t cap, uint32_t* got) {
    for (int i = 0; i < 50; ++i) {
        int32_t r = ws_kos_net_ops.recv(n, s, b, cap, got);
        if (r != WS_E_AGAIN) return r;
    }
    return WS_E_AGAIN;
}

/* Send with the engine's loop: the same bytes again until not WS_E_AGAIN */
static int32_t send_now(ws_kos_net* n, ws_handle s, const void* b, uint32_t len, uint32_t* sent) {
    for (int i = 0; i < 50; ++i) {
        int32_t r = ws_kos_net_ops.send(n, s, b, len, sent);
        if (r != WS_E_AGAIN) return r;
    }
    return WS_E_AGAIN;
}

static void test_errors(void) {
    CHECK_EQ(ws_kos_error(5), 5);
    CHECK_EQ(ws_kos_error(KOS_SC_OK), WS_OK);
    CHECK_EQ(ws_kos_error(KOS_SC_E_AGAIN), WS_E_AGAIN);
    CHECK_EQ(ws_kos_error(KOS_SC_E_ACCESS), WS_E_DENIED);
    CHECK_EQ(ws_kos_error(KOS_SC_E_EXISTS), WS_E_IN_USE);
    CHECK_EQ(ws_kos_error(KOS_SC_E_UNAVAILABLE), WS_E_ADDRESS);
    CHECK_EQ(ws_kos_error(KOS_SC_E_CAPACITY), WS_E_FULL);
    CHECK_EQ(ws_kos_error(KOS_SC_E_TIMEOUT), WS_E_TIMEOUT);
    CHECK_EQ(ws_kos_error(KOS_SC_E_IO), WS_E_IO);
    CHECK_EQ(ws_kos_error(KOS_SC_E_CONNREFUSED), WS_E_IO);
    CHECK_EQ(ws_kos_error(KOS_SC_E_OPERATION), WS_E_ADAPTER);
}

static void test_listen(void) {
    static ws_kos_net n;
    ws_handle l = -1;
    reset();
    ws_kos_net_init(&n, &fake);
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x7f000001u, 8080, 2, &l), WS_OK);
    CHECK_EQ(l, 0);
    CHECK(slept > 0);                       /* it waited for the bind answer */
    /* Refused before queueing, and refused by the worker's answer */
    listen_error = KOS_SC_E_EXISTS;
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x7f000001u, 8080, 2, &l), WS_E_IN_USE);
    listen_error = 0;
    listen_result = KOS_SC_E_ACCESS;
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0, 80, 2, &l), WS_E_DENIED);
    listen_result = KOS_SC_E_UNAVAILABLE;
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x0a00020fu, 8080, 2, &l), WS_E_ADDRESS);
    /* A worker that never answers: bounded wait, then the request is revoked */
    listen_result = 0;
    delay = 100000;
    slept = 0;
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x7f000001u, 8081, 2, &l), WS_E_TIMEOUT);
    CHECK(slept >= WS_KOS_WAIT_MS && slept <= WS_KOS_WAIT_MS + WS_KOS_STEP_MS);
    CHECK(fk[next_handle].cancelled);
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x7f000001u, 0, 2, &l), WS_E_INVALID);
    CHECK_EQ(ws_kos_net_ops.close(&n, 0), WS_OK);
    CHECK_EQ(ws_kos_net_ops.close(&n, 0), WS_E_INVALID);
    CHECK(fk[1].cancelled);                 /* a listener is revoked, not closed */
}

static void test_accept_recv_send(void) {
    static ws_kos_net n;
    ws_handle l, a, b;
    uint8_t buf[64];
    uint32_t got = 99, sent = 0;
    reset();
    ws_kos_net_init(&n, &fake);
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x7f000001u, 8080, 2, &l), WS_OK);
    /* Nobody connects: the accept stays queued */
    CHECK_EQ(ws_kos_net_ops.accept(&n, l, &a, 0, 0), WS_E_AGAIN);
    CHECK_EQ(fk[1].op, OP_ACCEPT);
    for (int i = 0; i < 10; ++i) CHECK_EQ(ws_kos_net_ops.accept(&n, l, &a, 0, 0), WS_E_AGAIN);
    /* A deadline passes: renewed, not an error */
    accept_timeouts = 1;
    CHECK_EQ(accept_now(&n, l, &a), WS_E_AGAIN);
    CHECK_EQ(accept_timeouts, 0);
    CHECK_EQ(fk[1].op, OP_ACCEPT);             /* and queued again */
    pending_connections = 2;
    CHECK_EQ(accept_now(&n, l, &a), WS_OK);
    CHECK_EQ(accept_now(&n, l, &b), WS_OK);
    CHECK(a != b && a != l && b != l);
    int32_t ka = n.conns[a].kernel, kb = n.conns[b].kernel;
    CHECK(ka > 0 && kb > 0 && ka != kb);
    /* Nothing sent yet, then two requests; a small buffer takes them in parts */
    CHECK_EQ(ws_kos_net_ops.recv(&n, a, buf, sizeof(buf), &got), WS_E_AGAIN);
    CHECK_EQ(got, 0);
    CHECK_EQ(recv_now(&n, a, buf, sizeof(buf), &got), WS_E_AGAIN);   /* answered "nothing yet" */
    memcpy(fk[ka].in, "GET / HTTP/1.1\r\n\r\n", 18); fk[ka].in_len = 18;
    memcpy(fk[kb].in, "HEAD", 4); fk[kb].in_len = 4;
    CHECK_EQ(recv_now(&n, a, buf, 5, &got), WS_OK);
    CHECK_EQ(got, 5);
    CHECK(!memcmp(buf, "GET /", 5));
    CHECK_EQ(recv_now(&n, a, buf, sizeof(buf), &got), WS_OK);
    CHECK_EQ(got, 13);
    CHECK(!memcmp(buf, " HTTP/1.1\r\n\r\n", 13));
    CHECK_EQ(recv_now(&n, b, buf, sizeof(buf), &got), WS_OK);
    CHECK_EQ(got, 4);
    /* A read queued when the reply is sent: its bytes wait for the next recv */
    CHECK_EQ(ws_kos_net_ops.recv(&n, b, buf, sizeof(buf), &got), WS_E_AGAIN);
    memcpy(fk[kb].in + 4, " /x", 3); fk[kb].in_len = 7;
    fk[kb].delay = 0;
    CHECK_EQ(send_now(&n, b, "HTTP/1.1 200 OK\r\n", 17, &sent), WS_OK);
    CHECK_EQ(sent, 17);
    CHECK(fk[kb].out_len == 17 && !memcmp(fk[kb].out, "HTTP/1.1 200 OK\r\n", 17));
    CHECK_EQ(recv_now(&n, b, buf, sizeof(buf), &got), WS_OK);
    CHECK_EQ(got, 3);
    CHECK(!memcmp(buf, " /x", 3));
    /* Partial writes and the 512-byte cap */
    static uint8_t big[1500];
    memset(big, 'x', sizeof(big));
    fk[ka].write_cap = 100;
    CHECK_EQ(send_now(&n, a, big, sizeof(big), &sent), WS_OK);
    CHECK_EQ(sent, 100);
    fk[ka].write_cap = 0;
    /* a send queues the write and returns at once; no waiting (#618) */
    const uint32_t slept_before = slept;
    CHECK_EQ(ws_kos_net_ops.send(&n, a, big, sizeof(big), &sent), WS_E_AGAIN);
    CHECK_EQ(sent, 0);
    CHECK_EQ(fk[ka].op, OP_WRITE);
    CHECK_EQ(fk[ka].out_len, 100 + KOS_USER_TCP_MAX_BYTES);      /* copied once, at submit */
    /* meanwhile a recv on that stream waits, and queues nothing */
    CHECK_EQ(ws_kos_net_ops.recv(&n, a, buf, sizeof(buf), &got), WS_E_AGAIN);
    CHECK_EQ(fk[ka].op, OP_WRITE);
    CHECK_EQ(send_now(&n, a, big, sizeof(big), &sent), WS_OK);
    CHECK_EQ(sent, KOS_USER_TCP_MAX_BYTES);
    CHECK_EQ(fk[ka].out_len, 100 + KOS_USER_TCP_MAX_BYTES);      /* not written twice */
    CHECK_EQ(slept, slept_before);
    /* the kernel's send buffer is full: WS_E_AGAIN, the next call writes again */
    fk[ka].write_cap = 0;
    CHECK_EQ(ws_kos_net_ops.send(&n, a, "abc", 3, &sent), WS_E_AGAIN);
    fk[ka].result = KOS_SC_E_AGAIN;
    fk[ka].out_len -= 3;
    fk[ka].delay = 0;
    CHECK_EQ(ws_kos_net_ops.send(&n, a, "abc", 3, &sent), WS_E_AGAIN);     /* the answer: full */
    CHECK_EQ(fk[ka].op, OP_NONE);
    CHECK_EQ(ws_kos_net_ops.send(&n, a, "abc", 3, &sent), WS_E_AGAIN);     /* queued again */
    CHECK_EQ(fk[ka].op, OP_WRITE);
    CHECK_EQ(send_now(&n, a, "abc", 3, &sent), WS_OK);
    CHECK_EQ(sent, 3);
    CHECK(!memcmp(fk[ka].out + fk[ka].out_len - 3, "abc", 3));
    /* End of stream, then an orderly close (FIN) */
    fk[ka].peer_fin = 1;
    CHECK_EQ(recv_now(&n, a, buf, sizeof(buf), &got), WS_OK);
    CHECK_EQ(got, 0);
    CHECK_EQ(recv_now(&n, a, buf, sizeof(buf), &got), WS_OK);
    CHECK_EQ(got, 0);
    CHECK_EQ(ws_kos_net_ops.close(&n, a), WS_OK);
    CHECK(fk[ka].closed && !fk[ka].cancelled);
    /* Unread data: revoked instead */
    memcpy(fk[kb].in + 7, "zz", 2); fk[kb].in_len = 9;
    CHECK_EQ(ws_kos_net_ops.recv(&n, b, buf, sizeof(buf), &got), WS_E_AGAIN);
    CHECK_EQ(ws_kos_net_ops.close(&n, b), WS_OK);
    CHECK(fk[kb].cancelled);
    /* Closed with a write still waiting for its answer: revoked */
    pending_connections = 1;
    ws_handle w;
    CHECK_EQ(accept_now(&n, l, &w), WS_OK);
    const int32_t kw = n.conns[w].kernel;
    CHECK_EQ(ws_kos_net_ops.send(&n, w, "x", 1, &sent), WS_E_AGAIN);
    CHECK_EQ(ws_kos_net_ops.close(&n, w), WS_OK);
    CHECK(fk[kw].cancelled && !fk[kw].closed);
    /* Handles of the wrong kind or closed */
    CHECK_EQ(ws_kos_net_ops.recv(&n, l, buf, sizeof(buf), &got), WS_E_INVALID);
    CHECK_EQ(ws_kos_net_ops.accept(&n, a, &b, 0, 0), WS_E_INVALID);
    CHECK_EQ(ws_kos_net_ops.send(&n, a, "x", 1, &sent), WS_E_INVALID);
    CHECK_EQ(ws_kos_net_ops.send(&n, 99, "x", 1, &sent), WS_E_INVALID);
}

static void test_stream_errors_and_table(void) {
    static ws_kos_net n;
    ws_handle l, s, c;
    uint8_t buf[8];
    uint32_t got;
    reset();
    ws_kos_net_init(&n, &fake);
    CHECK_EQ(ws_kos_net_ops.listen(&n, 0x7f000001u, 8080, 2, &l), WS_OK);
    /* Loopback health check: only 127.0.0.1 */
    CHECK_EQ(ws_kos_connect(&n, 0x0a000202u, 8080, &c), WS_E_DENIED);
    CHECK_EQ(ws_kos_connect(&n, 0x7f000001u, 8080, &c), WS_OK);
    connect_result = KOS_SC_E_IO;
    CHECK_EQ(ws_kos_connect(&n, 0x7f000001u, 8080, &s), WS_E_IO);
    connect_result = 0;
    /* A reset stream reports WS_E_IO */
    pending_connections = 1;
    CHECK_EQ(accept_now(&n, l, &s), WS_OK);
    CHECK_EQ(ws_kos_net_ops.recv(&n, s, buf, sizeof(buf), &got), WS_E_AGAIN);
    fk[n.conns[s].kernel].used = 0;          /* the kernel forgot it */
    CHECK_EQ(recv_now(&n, s, buf, sizeof(buf), &got), WS_E_INVALID);
    CHECK_EQ(ws_kos_net_ops.close(&n, s), WS_OK);
    /* The table fills up: WS_E_FULL, and accept leaves the connection queued */
    ws_handle h[WS_KOS_HANDLES];
    int opened = 0;
    while (ws_kos_connect(&n, 0x7f000001u, 8080, &h[opened]) == WS_OK) ++opened;
    CHECK_EQ(opened, WS_KOS_HANDLES - 2);
    CHECK_EQ(ws_kos_connect(&n, 0x7f000001u, 8080, &s), WS_E_FULL);
    pending_connections = 1;
    CHECK_EQ(ws_kos_net_ops.accept(&n, l, &s, 0, 0), WS_E_AGAIN);
    CHECK_EQ(accept_now(&n, l, &s), WS_E_FULL);
    CHECK_EQ(pending_connections, 1);
    CHECK_EQ(ws_kos_net_ops.close(&n, h[0]), WS_OK);
    CHECK_EQ(accept_now(&n, l, &s), WS_OK);
    CHECK_EQ(pending_connections, 0);
}

int main(void) {
    test_errors();
    test_listen();
    test_accept_recv_send();
    test_stream_errors_and_table();
    printf("ws_kos_net: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
