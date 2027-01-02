/* Host test of the connection service (#618, #619; ws_server.c): the real
 * engine, parser, router and static handler, with fake sockets, files and
 * TLS sessions (the handshake scripted: steps, refusal, stall; application
 * bytes pass through unchanged, so responses compare with the files). Clients
 * are scripted: how their request arrives (in pieces, late, never), how
 * fast they take the response (all, a few bytes, nothing), whether they
 * leave or reset. Every response is checked byte for byte against the
 * file, and every socket and file handle must be closed at the end.
 *
 *   cc -std=c11 -Wall -Wextra -Werror -I kernel/user/webserver \
 *      kernel/tests/webserver/test_ws_server.c $(ls kernel/user/webserver/ws_*.c) [seed] */
#include "ws_server.h"
#include "ws_static.h"
#include "ws_config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures, checks;
#define CHECK(c) do { ++checks; if (!(c)) { ++failures; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); ++checks; \
    if (a_ != b_) { ++failures; printf("FAIL %s:%d: %s = %lld, expected %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

/* ---- files ---- */
enum { FILES = 4, BIG = 300 * 1024 };
static const char* file_name[FILES] = { "index.html", "site.css", "big.html", "empty.html" };
static uint8_t* file_data[FILES];
static uint32_t file_size[FILES];

/* ---- clients and the fake platform ---- */
enum { CLIENTS = 64, OUT_MAX = BIG + 4096 };
typedef struct client {
    int used, accepted, closed, revoked;
    ws_handle h;
    const char* request;            /* sent in pieces of rx_chunk bytes */
    uint32_t req_len, req_off, rx_chunk;
    int fin;                        /* end of stream after the request */
    uint32_t tx_cap;                /* bytes taken per send; 0: none (full window) */
    int reset_after;                /* > 0: the send after this many bytes fails */
    uint8_t* out;
    uint32_t out_len;
    /* HTTPS (#619): arrives on the HTTPS listener; its handshake needs
     * hs_need calls, or fails, or never ends */
    int secure, hs_need, hs_calls, hs_fail, hs_stall, handshaken, session_open, notify;
} client;

typedef struct fake {
    uint64_t now;
    int stop;
    client c[CLIENTS];
    int queue[CLIENTS], queued;     /* clients waiting for accept, in order */
    int listener_open, root_open, files_open, peak_files;   /* listener_open: 1 HTTP, 2 HTTPS */
    int accepts;                    /* accept calls */
    int32_t accept_error;
    int creds_open, sessions_open, session_fail;
    int order[CLIENTS], taken;      /* secure flag of each accepted client, in order */
} fake;
static fake F;

static client* by_handle(ws_handle h) {
    for (int i = 0; i < CLIENTS; ++i)
        if (F.c[i].used && F.c[i].accepted && !F.c[i].closed && F.c[i].h == h) return &F.c[i];
    return 0;
}

/* the HTTP listener is 1000 (port 8080), the HTTPS one 1001 (8443) */
static int32_t n_listen(void* ctx, uint32_t a, uint16_t p, uint32_t b, ws_handle* out) {
    (void)ctx; (void)a; (void)b;
    const int bit = p == 8443 ? 2 : 1;
    if (F.listener_open & bit) return WS_E_IN_USE;
    F.listener_open |= bit;
    *out = p == 8443 ? 1001 : 1000;
    return WS_OK;
}
static ws_handle next_handle = 1;
static int32_t n_accept(void* ctx, ws_handle l, ws_handle* out, uint32_t* a, uint16_t* p) {
    (void)ctx; (void)a; (void)p;
    ++F.accepts;
    const int bit = l == 1001 ? 2 : l == 1000 ? 1 : 0;
    if (!bit || !(F.listener_open & bit)) return WS_E_INVALID;
    if (F.accept_error) return F.accept_error;
    int k = 0;
    while (k < F.queued && F.c[F.queue[k]].secure != (bit == 2)) ++k;
    if (k == F.queued) return WS_E_AGAIN;
    client* c = &F.c[F.queue[k]];
    memmove(F.queue + k, F.queue + k + 1, sizeof(int) * (size_t)(--F.queued - k));
    F.order[F.taken++] = c->secure;
    c->accepted = 1;
    c->h = next_handle++;
    *out = c->h;
    return WS_OK;
}
static int32_t n_recv(void* ctx, ws_handle h, void* buf, uint32_t cap, uint32_t* got) {
    (void)ctx;
    client* c = by_handle(h);
    *got = 0;
    if (!c) return WS_E_INVALID;
    if (c->req_off < c->req_len && c->rx_chunk) {
        uint32_t n = c->req_len - c->req_off;
        if (n > c->rx_chunk) n = c->rx_chunk;
        if (n > cap) n = cap;
        memcpy(buf, c->request + c->req_off, n);
        c->req_off += n;
        *got = n;
        return WS_OK;
    }
    if (c->req_off == c->req_len && c->fin) return WS_OK;      /* end of stream */
    return WS_E_AGAIN;
}
static int32_t n_send(void* ctx, ws_handle h, const void* buf, uint32_t len, uint32_t* sent) {
    (void)ctx;
    client* c = by_handle(h);
    *sent = 0;
    if (!c || !len) return WS_E_INVALID;
    if (c->reset_after > 0 && c->out_len >= (uint32_t)c->reset_after) return WS_E_IO;
    if (!c->tx_cap) return WS_E_AGAIN;
    uint32_t n = len < c->tx_cap ? len : c->tx_cap;
    if (c->out_len + n > OUT_MAX) n = OUT_MAX - c->out_len;
    memcpy(c->out + c->out_len, buf, n);
    c->out_len += n;
    *sent = n;
    return WS_OK;
}
static int32_t n_close(void* ctx, ws_handle h) {
    (void)ctx;
    if (h == 1000 || h == 1001) {
        const int bit = h == 1001 ? 2 : 1;
        CHECK(F.listener_open & bit);
        F.listener_open &= ~bit;
        return WS_OK;
    }
    client* c = by_handle(h);
    if (!c) return WS_E_INVALID;
    CHECK(!c->session_open);                /* the session is freed before its socket closes */
    c->closed = 1;
    return WS_OK;
}

/* ---- TLS: sessions are 5000 + the socket ---- */
static int32_t t_cred(void* ctx, const char* n, uint32_t len, ws_handle* out) {
    (void)ctx;
    CHECK(len == 3 && !memcmp(n, "lab", 3));
    ++F.creds_open;
    *out = 4000;
    return WS_OK;
}
static int32_t t_cred_close(void* ctx, ws_handle h) {
    (void)ctx;
    CHECK_EQ(h, 4000);
    CHECK_EQ(F.sessions_open, 0);           /* no session outlives the credentials */
    --F.creds_open;
    return WS_OK;
}
static client* by_session(ws_handle s) {
    client* c = by_handle(s - 5000);
    return c && c->session_open ? c : 0;
}
static int32_t t_open(void* ctx, ws_handle cred, ws_handle sock, ws_handle* out) {
    (void)ctx;
    client* c = by_handle(sock);
    CHECK(cred == 4000 && c && c->secure && !c->session_open);
    if (!c) return WS_E_INVALID;
    if (F.session_fail) return WS_E_MEMORY;
    c->session_open = 1;
    ++F.sessions_open;
    *out = sock + 5000;
    return WS_OK;
}
static int32_t t_handshake(void* ctx, ws_handle s) {
    (void)ctx;
    client* c = by_session(s);
    if (!c || c->handshaken) return WS_E_INVALID;
    if (c->hs_fail) return WS_E_TLS;
    if (c->hs_stall || ++c->hs_calls < c->hs_need) return WS_E_AGAIN;
    c->handshaken = 1;
    return WS_OK;
}
static int32_t t_recv(void* ctx, ws_handle s, void* b, uint32_t cap, uint32_t* got) {
    client* c = by_session(s);
    CHECK(c && c->handshaken);
    return c ? n_recv(ctx, c->h, b, cap, got) : WS_E_INVALID;
}
static int32_t t_send(void* ctx, ws_handle s, const void* b, uint32_t len, uint32_t* sent) {
    client* c = by_session(s);
    CHECK(c && c->handshaken);
    return c ? n_send(ctx, c->h, b, len, sent) : WS_E_INVALID;
}
static int32_t t_shutdown(void* ctx, ws_handle s) {
    (void)ctx;
    client* c = by_session(s);
    CHECK(c && c->handshaken);
    if (!c) return WS_E_INVALID;
    return ++c->notify == 1 ? WS_E_AGAIN : WS_OK;   /* the alert goes out on the second call */
}
static int32_t t_close(void* ctx, ws_handle s) {
    (void)ctx;
    client* c = by_session(s);
    CHECK(c != 0);
    if (!c) return WS_E_INVALID;
    c->session_open = 0;
    --F.sessions_open;
    return WS_OK;
}
static int32_t f_open_root(void* ctx, const char* p, uint32_t n, ws_handle* out) {
    (void)ctx; (void)p; (void)n;
    F.root_open = 1;
    *out = 2000;
    return WS_OK;
}
/* file handles: 3000 + slot, with the file index kept */
static int file_of[64];
static int32_t f_open(void* ctx, ws_handle r, const char* p, uint32_t n, ws_handle* out) {
    (void)ctx;
    if (r != 2000) return WS_E_INVALID;
    for (int i = 0; i < FILES; ++i)
        if (strlen(file_name[i]) == n && !memcmp(file_name[i], p, n)) {
            for (int k = 0; k < 64; ++k)
                if (!file_of[k]) {
                    file_of[k] = i + 1;
                    *out = 3000 + k;
                    if (++F.files_open > F.peak_files) F.peak_files = F.files_open;
                    return WS_OK;
                }
            return WS_E_FULL;
        }
    return WS_E_NOT_FOUND;
}
static int file_at(ws_handle h) {
    return h >= 3000 && h < 3064 && file_of[h - 3000] ? file_of[h - 3000] - 1 : -1;
}
static int32_t f_size(void* ctx, ws_handle h, uint64_t* out) {
    (void)ctx;
    const int i = file_at(h);
    if (i < 0) return WS_E_INVALID;
    *out = file_size[i];
    return WS_OK;
}
static int32_t f_read(void* ctx, ws_handle h, uint64_t o, void* b, uint32_t n, uint32_t* got) {
    (void)ctx;
    const int i = file_at(h);
    *got = 0;
    if (i < 0) return WS_E_INVALID;
    if (o >= file_size[i]) return WS_OK;
    const uint32_t k = (uint32_t)(file_size[i] - o < n ? file_size[i] - o : n);
    memcpy(b, file_data[i] + o, k);
    *got = k;
    return WS_OK;
}
static int32_t f_close(void* ctx, ws_handle h) {
    (void)ctx;
    if (h == 2000) { F.root_open = 0; return WS_OK; }
    if (file_at(h) < 0) return WS_E_INVALID;
    file_of[h - 3000] = 0;
    --F.files_open;
    return WS_OK;
}
static uint64_t c_mono(void* ctx) { (void)ctx; return F.now; }
static int32_t c_utc(void* ctx, int64_t* out) { (void)ctx; *out = 1798761600; return WS_OK; }
static int32_t e_fill(void* ctx, void* b, uint32_t n) { (void)ctx; memset(b, 0x5A, n); return WS_OK; }
static int stop_req(void* ctx) { (void)ctx; return F.stop; }

static const ws_net_ops net_ops = { n_listen, n_accept, n_recv, n_send, n_close };
static const ws_fs_ops fs_ops = { f_open_root, f_open, f_size, f_read, f_close };
static const ws_clock_ops clock_ops = { c_mono, c_utc };
static const ws_entropy_ops entropy_ops = { e_fill };
static const ws_tls_ops tls_ops = { t_cred, t_cred_close, t_open, t_handshake, t_recv, t_send, t_shutdown, t_close };
static uint8_t arena[WS_MEMORY_BUDGET];

static ws_engine engine;
static ws_static_state static_state;
static ws_server server;
static int done_count, done_by_end[7];
static ws_conn_result last_done;

static void on_done(void* ctx, const ws_conn_result* r) {
    (void)ctx;
    ++done_count;
    if (r->end < 7) ++done_by_end[r->end];
    last_done = *r;
}

enum { PLAIN = 1, SECURE = 2 };    /* which listeners fresh_with opens */

static void fresh_with(uint32_t max_connections, int sides, const char* extra) {
    for (int i = 0; i < CLIENTS; ++i) free(F.c[i].out);
    memset(&F, 0, sizeof F);
    memset(file_of, 0, sizeof file_of);
    F.now = 1000;
    done_count = 0;
    memset(done_by_end, 0, sizeof done_by_end);
    const ws_platform p = { WS_PLATFORM_ABI, &F, &net_ops, &fs_ops, &clock_ops, &entropy_ops,
                            &tls_ops, 0, stop_req, arena, sizeof arena };
    ws_handler h;
    memset(&static_state, 0, sizeof static_state);
    ws_static_handler(&h, &static_state);
    CHECK_EQ(ws_engine_init(&engine, &p), WS_OK);
    CHECK_EQ(ws_engine_register_handler(&engine, &h), WS_OK);
    char text[512];
    snprintf(text, sizeof text, "format = kos-webserver 1\nroot = /srv/www\nlisten = 127.0.0.1\n"
             "http = %s\nhttp_port = 8080\nhttps = %s\nhttps_port = 8443\ncertificate = lab\n"
             "max_connections = %u\n%s", sides & PLAIN ? "on" : "off", sides & SECURE ? "on" : "off",
             max_connections, extra ? extra : "");
    ws_diag d;
    CHECK_EQ(ws_engine_load_text(&engine, text, strlen(text), &d), WS_OK);
    CHECK_EQ(ws_engine_start(&engine), WS_OK);
    CHECK_EQ(ws_server_start(&server, &engine, on_done, 0), WS_OK);
}

static void fresh(uint32_t max_connections, const char* extra) {
    fresh_with(max_connections, PLAIN, extra);
}

static int connect_client(const char* request, uint32_t rx_chunk, uint32_t tx_cap) {
    for (int i = 0; i < CLIENTS; ++i) {
        client* c = &F.c[i];
        if (c->used) continue;
        memset(c, 0, sizeof *c);
        c->used = 1;
        c->request = request;
        c->req_len = (uint32_t)strlen(request);
        c->rx_chunk = rx_chunk;
        c->tx_cap = tx_cap;
        c->out = malloc(OUT_MAX);
        F.queue[F.queued++] = i;
        return i;
    }
    return -1;
}

/* turns of the loop, 10 ms apart, as the Ring 3 service runs them */
static uint32_t turns(int n) {
    uint32_t progress = 0;
    for (int i = 0; i < n; ++i) {
        progress += ws_server_poll(&server);
        F.now += 10;
    }
    return progress;
}

static int run_until_closed(int idx, int budget) {
    for (int i = 0; i < budget && !F.c[idx].closed; ++i) turns(1);
    return F.c[idx].closed;
}

/* status, and the body when the head says 200 */
static int parse_response(const client* c, int* status, const uint8_t** body, uint32_t* body_len, int64_t* length) {
    const uint8_t* end = 0;
    for (uint32_t i = 0; i + 3 < c->out_len; ++i)
        if (!memcmp(c->out + i, "\r\n\r\n", 4)) { end = c->out + i + 4; break; }
    if (!end || c->out_len < 12 || memcmp(c->out, "HTTP/1.1 ", 9)) return 0;
    *status = atoi((const char*)c->out + 9);
    *body = end;
    *body_len = (uint32_t)(c->out + c->out_len - end);
    const char* cl = strstr((const char*)c->out, "Content-Length: ");
    *length = cl && (const uint8_t*)cl < end ? atoll(cl + 16) : -1;
    return 1;
}

static int served_exactly(int idx, int file) {
    int status; const uint8_t* body; uint32_t len; int64_t length;
    const client* c = &F.c[idx];
    if (!c->closed || !parse_response(c, &status, &body, &len, &length)) return 0;
    return status == 200 && length == file_size[file] && len == file_size[file] &&
           !memcmp(body, file_data[file], len);
}

static int status_of(int idx) {
    int status; const uint8_t* body; uint32_t len; int64_t length;
    return parse_response(&F.c[idx], &status, &body, &len, &length) ? status : 0;
}

static void nothing_left(void) {
    CHECK_EQ(F.files_open, 0);
    CHECK_EQ(F.sessions_open, 0);
    CHECK_EQ(server.stats.open, 0);
    CHECK_EQ(engine.connections, 0);
    for (int i = 0; i < CLIENTS; ++i)
        if (F.c[i].used && F.c[i].accepted) CHECK(F.c[i].closed);
}

static const char* GET_INDEX = "GET /index.html HTTP/1.1\r\nHost: k\r\n\r\n";
static const char* GET_BIG = "GET /big.html HTTP/1.1\r\nHost: k\r\n\r\n";

static void test_start_refused(void) {
    fresh(2, 0);
    ws_server s2;
    ws_server_stop(&server);
    CHECK_EQ(ws_server_start(&s2, &engine, 0, 0), WS_E_STATE);      /* stopped engine */
    CHECK_EQ(F.listener_open, 0);
    CHECK_EQ(F.root_open, 0);
    /* an arena too small for the pool */
    const ws_platform p = { WS_PLATFORM_ABI, &F, &net_ops, &fs_ops, &clock_ops, &entropy_ops,
                            0, 0, stop_req, arena, WS_MEMORY_BUDGET };
    CHECK_EQ(ws_engine_init(&engine, &p), WS_OK);
    ws_handler h;
    ws_static_handler(&h, &static_state);
    CHECK_EQ(ws_engine_register_handler(&engine, &h), WS_OK);
    const char* t = "format = kos-webserver 1\nroot = /srv/www\nhttp = on\nmax_connections = 4\n";
    ws_diag d;
    CHECK_EQ(ws_engine_load_text(&engine, t, strlen(t), &d), WS_OK);
    CHECK_EQ(ws_engine_start(&engine), WS_OK);
    engine.platform.arena_size = 1024;
    CHECK_EQ(ws_server_start(&s2, &engine, 0, 0), WS_E_MEMORY);
    engine.platform.arena_size = sizeof arena;
    ws_engine_stop(&engine);
    CHECK_EQ(ws_server_poll(&s2), 0);
}

static void test_one_request(void) {
    fresh(3, 0);
    CHECK_EQ(turns(5), 0);                  /* idle: no progress, the caller sleeps */
    int a = connect_client(GET_INDEX, 1000, 100000);
    CHECK(run_until_closed(a, 20));
    CHECK(served_exactly(a, 0));
    CHECK_EQ(server.request.secure, 0);
    CHECK(strstr((char*)F.c[a].out, "Content-Type: text/html; charset=utf-8\r\n") != 0);
    CHECK(strstr((char*)F.c[a].out, "Connection: close\r\n") != 0);
    CHECK_EQ(done_count, 1);
    CHECK_EQ(last_done.status, 200);
    CHECK_EQ(last_done.end, WS_END_DONE);
    CHECK_EQ(last_done.body, file_size[0]);
    CHECK_EQ(server.stats.status_2xx, 1);
    CHECK_EQ(server.stats.body_bytes, file_size[0]);
    /* HEAD, an empty file, 404, 403 and 405 */
    int h = connect_client("HEAD /site.css HTTP/1.1\r\nHost: k\r\n\r\n", 7, 50);
    int e = connect_client("GET /empty.html HTTP/1.1\r\nHost: k\r\n\r\n", 1000, 1000);
    int m = connect_client("GET /missing.html HTTP/1.1\r\nHost: k\r\n\r\n", 1000, 1000);
    int t = connect_client("GET /x.txt HTTP/1.1\r\nHost: k\r\n\r\n", 1000, 1000);
    int p = connect_client("POST / HTTP/1.1\r\nHost: k\r\nContent-Length: 0\r\n\r\n", 1000, 1000);
    for (int i = 0; i < 100 && !(F.c[h].closed && F.c[e].closed && F.c[m].closed && F.c[t].closed && F.c[p].closed); ++i)
        turns(1);
    int status; const uint8_t* body; uint32_t len; int64_t length;
    CHECK(parse_response(&F.c[h], &status, &body, &len, &length));
    CHECK(status == 200 && length == file_size[1] && len == 0);
    CHECK(served_exactly(e, 3));
    CHECK_EQ(status_of(m), 404);
    CHECK_EQ(status_of(t), 403);
    CHECK_EQ(status_of(p), 405);
    CHECK_EQ(last_done.result == WS_E_NOT_FOUND || last_done.result == WS_E_FORBIDDEN ||
             last_done.result == WS_E_METHOD || last_done.result == WS_OK, 1);
    CHECK_EQ(server.stats.status_4xx, 3);
    nothing_left();
    CHECK_EQ(server.stats.peak <= 3 + 1, 1);
}

/* three slow clients share the pool; every one moves each few turns */
static void test_concurrent_and_fair(void) {
    fresh(3, 0);
    int c[3];
    for (int i = 0; i < 3; ++i) c[i] = connect_client(GET_BIG, 64, 512);
    turns(30);
    for (int i = 0; i < 3; ++i) CHECK(F.c[c[i]].out_len > 2000);  /* all three are moving */
    uint32_t before[3];
    for (int k = 0; k < 20; ++k) {
        for (int i = 0; i < 3; ++i) before[i] = F.c[c[i]].out_len;
        turns(2);
        for (int i = 0; i < 3; ++i) CHECK(F.c[c[i]].out_len > before[i]);
    }
    for (int i = 0; i < 3; ++i) CHECK(run_until_closed(c[i], 5000));
    for (int i = 0; i < 3; ++i) CHECK(served_exactly(c[i], 2));
    CHECK_EQ(server.stats.peak, 3);
    CHECK(F.peak_files <= 3);
    nothing_left();
}

/* the pool full: the busy slot answers 503; beyond it, clients wait */
static void test_busy(void) {
    fresh(2, 0);
    int a = connect_client(GET_BIG, 1000, 256);
    int b = connect_client(GET_BIG, 1000, 256);
    turns(4);
    int busy = connect_client(GET_INDEX, 1000, 1000);
    CHECK(run_until_closed(busy, 20));
    CHECK_EQ(status_of(busy), 503);
    CHECK(strstr((char*)F.c[busy].out, "Retry-After: 1\r\n") != 0);
    CHECK_EQ(server.stats.busy, 1);
    /* the busy slot taken by a silent client: the next one waits */
    int silent = connect_client("", 0, 1000);
    int waiting = connect_client(GET_INDEX, 1000, 100000);
    turns(3);
    CHECK(F.c[silent].accepted);
    CHECK(!F.c[waiting].accepted);
    CHECK_EQ(server.stats.open, 3);         /* never more than the pool + 1 */
    /* the silent one gets 408 after the busy slot's short wait, then the
     * waiting one is answered 503 or, once a slot frees, served */
    CHECK(run_until_closed(silent, WS_SERVER_BUSY_MS / 10 + 20));
    CHECK_EQ(status_of(silent), 408);
    CHECK(run_until_closed(a, 10000) && run_until_closed(b, 10000));
    CHECK(served_exactly(a, 2) && served_exactly(b, 2));
    CHECK(run_until_closed(waiting, 100));
    CHECK(status_of(waiting) == 503 || served_exactly(waiting, 0));
    int later = connect_client(GET_INDEX, 1000, 100000);
    CHECK(run_until_closed(later, 50));
    CHECK(served_exactly(later, 0));
    nothing_left();
}

static void test_request_deadlines(void) {
    fresh(3, "header_timeout_ms = 2000\n");
    /* nothing at all, then a partial request: 408 at the deadline */
    int none = connect_client("", 0, 1000);
    int part = connect_client("GET /index.html HTTP/1.1\r\nHo", 5, 1000);
    turns(150);
    CHECK(!F.c[none].closed && !F.c[part].closed);
    turns(60);
    CHECK_EQ(status_of(none), 408);
    CHECK_EQ(status_of(part), 408);
    CHECK(F.c[none].closed && F.c[part].closed);
    /* a client that says nothing and leaves: closed without a response */
    int gone = connect_client("", 0, 1000);
    F.c[gone].fin = 1;
    CHECK(run_until_closed(gone, 10));
    CHECK_EQ(F.c[gone].out_len, 0);
    /* leaves half way through the request: 400 */
    int half = connect_client("GET /index.html HT", 100, 1000);
    F.c[half].fin = 1;
    CHECK(run_until_closed(half, 10));
    CHECK_EQ(status_of(half), 400);
    /* a header section over its limit: 431 */
    static char huge[9000];
    strcpy(huge, "GET / HTTP/1.1\r\nHost: k\r\nX: ");
    memset(huge + strlen(huge), 'a', 8000);
    strcat(huge, "\r\n\r\n");
    int big = connect_client(huge, 512, 1000);
    CHECK(run_until_closed(big, 100));
    CHECK_EQ(status_of(big), 431);
    CHECK_EQ(server.stats.timeouts, 2);
    nothing_left();
}

/* a client that stops taking bytes, one that reads too slowly, one that
 * resets: each cut, never padded, its file closed */
static void test_slow_and_gone(void) {
    fresh(3, "send_timeout_ms = 5000\n");
    int stall = connect_client(GET_BIG, 1000, 512);
    turns(10);
    const uint32_t had = F.c[stall].out_len;
    CHECK(had > 0 && !F.c[stall].closed);
    F.c[stall].tx_cap = 0;                  /* the client's window stays full */
    turns(490);
    CHECK(!F.c[stall].closed);
    turns(20);
    CHECK(F.c[stall].closed);
    CHECK_EQ(F.c[stall].out_len, had);
    CHECK_EQ(last_done.end, WS_END_TIMEOUT);
    CHECK_EQ(F.files_open, 0);

    /* 16 bytes every 10 ms is 1.6 KB/s: under the minimum rate, cut at
     * send_timeout + 1 s per 8 KiB, before the whole file */
    int slow = connect_client(GET_BIG, 1000, 16);
    const uint64_t t0 = F.now;
    CHECK(run_until_closed(slow, 100000));
    const uint64_t limit = 5000 + ((BIG >> WS_SERVER_MIN_RATE_SHIFT) + 1) * 1000;
    CHECK(F.now - t0 >= limit && F.now - t0 <= limit + 100);
    CHECK(F.c[slow].out_len < BIG);
    CHECK_EQ(last_done.end, WS_END_TIMEOUT);

    int reset = connect_client(GET_BIG, 1000, 512);
    F.c[reset].reset_after = 20000;
    CHECK(run_until_closed(reset, 1000));
    CHECK_EQ(last_done.end, WS_END_GONE);
    CHECK(F.c[reset].out_len >= 20000 && F.c[reset].out_len < 20000 + 512);
    CHECK_EQ(server.stats.gone, 1);
    CHECK_EQ(server.stats.timeouts, 2);
    nothing_left();

    /* afterwards the server still serves normally */
    int ok = connect_client(GET_INDEX, 1000, 100000);
    CHECK(run_until_closed(ok, 20));
    CHECK(served_exactly(ok, 0));
}

/* stop with transfers in flight: everything released */
static void test_stop(void) {
    fresh(3, 0);
    int a = connect_client(GET_BIG, 1000, 512);
    int b = connect_client(GET_BIG, 1000, 512);
    int r = connect_client("GET /index.html HTTP/1.1\r\n", 5, 512);
    turns(10);
    CHECK_EQ(server.stats.open, 3);
    CHECK_EQ(F.files_open, 2);
    F.stop = 1;
    CHECK_EQ(ws_server_poll(&server), 0);
    CHECK(!ws_server_running(&server));
    CHECK(F.c[a].closed && F.c[b].closed && F.c[r].closed);
    CHECK(F.c[a].out_len < BIG);
    CHECK_EQ(F.files_open, 0);
    CHECK_EQ(F.listener_open, 0);
    CHECK_EQ(F.root_open, 0);
    CHECK_EQ(engine.state, WS_STATE_STOPPED);
    CHECK_EQ(done_by_end[WS_END_STOPPED], 3);
    ws_server_stop(&server);                /* again: harmless */
    CHECK_EQ(ws_server_poll(&server), 0);
    /* a restart after the stop */
    F.stop = 0;
    CHECK_EQ(ws_engine_start(&engine), WS_OK);
    CHECK_EQ(ws_server_start(&server, &engine, on_done, 0), WS_OK);
    int c = connect_client(GET_INDEX, 1000, 100000);
    CHECK(run_until_closed(c, 20));
    CHECK(served_exactly(c, 0));
    /* a listener that fails: no more accepts, the open ones finish */
    int d = connect_client(GET_BIG, 1000, 4096);
    turns(2);
    F.accept_error = WS_E_IO;
    int e2 = connect_client(GET_INDEX, 1000, 1000);
    turns(3);
    CHECK(server.accept_failed && server.listener_error == WS_E_IO);
    const int accepts = F.accepts;
    CHECK(run_until_closed(d, 2000));
    CHECK(served_exactly(d, 2));
    CHECK_EQ(F.accepts, accepts);
    CHECK(!F.c[e2].accepted);
    ws_server_stop(&server);
    nothing_left();
}

/* an accept limit: exactly that many are taken, and all of them finish */
static void test_accept_limit(void) {
    fresh(3, 0);
    server.accept_limit = 4;
    int ids[6];
    for (int i = 0; i < 6; ++i) ids[i] = connect_client(i == 2 ? GET_BIG : GET_INDEX, 1000, 4096);
    for (int i = 0; i < 2000 && (server.stats.accepted < 4 || server.stats.open); ++i) turns(1);
    CHECK_EQ(server.stats.accepted, 4);
    CHECK_EQ(server.stats.open, 0);
    int served = 0, busy = 0;
    for (int i = 0; i < 6; ++i) {
        if (!F.c[ids[i]].accepted) continue;
        CHECK(F.c[ids[i]].closed);
        if (served_exactly(ids[i], i == 2 ? 2 : 0)) ++served;
        else if (status_of(ids[i]) == 503) ++busy;
    }
    CHECK_EQ(served + busy, 4);
    CHECK(!F.c[ids[4]].accepted && !F.c[ids[5]].accepted);
    CHECK_EQ(turns(20), 0);                 /* nothing more is taken */
    ws_server_stop(&server);
    nothing_left();
}

/* HTTPS (#619): handshake first, then the same request and response through
 * the session, close_notify after a complete response; a refused, stalled
 * or impossible session ends with nothing sent at all */
static int connect_secure(const char* request, uint32_t rx_chunk, uint32_t tx_cap, int hs_need) {
    const int i = connect_client(request, rx_chunk, tx_cap);
    F.c[i].secure = 1;
    F.c[i].hs_need = hs_need;
    return i;
}

static void test_https(void) {
    fresh_with(3, SECURE, "header_timeout_ms = 2000\n");
    CHECK_EQ(F.listener_open, 2);           /* only the HTTPS listener */
    CHECK_EQ(F.creds_open, 1);
    int a = connect_secure(GET_INDEX, 1000, 100000, 4);
    CHECK(run_until_closed(a, 50));
    CHECK(served_exactly(a, 0));
    CHECK_EQ(F.c[a].hs_calls, 4);
    CHECK_EQ(F.c[a].notify, 2);             /* close_notify, once more until it went out */
    CHECK_EQ(last_done.end, WS_END_DONE);
    CHECK_EQ(last_done.secure, 1);
    CHECK_EQ(server.request.secure, 1);     /* the handler hears the request came over TLS */
    CHECK_EQ(server.stats.tls_handshakes, 1);

    /* a big file to a slow reader, exact */
    int big = connect_secure(GET_BIG, 64, 700, 2);
    CHECK(run_until_closed(big, 20000));
    CHECK(served_exactly(big, 2));

    /* refused handshake (another version, garbage): closed, nothing sent */
    int bad = connect_secure(GET_INDEX, 1000, 1000, 1);
    F.c[bad].hs_fail = 1;
    CHECK(run_until_closed(bad, 10));
    CHECK_EQ(F.c[bad].out_len, 0);
    CHECK_EQ(last_done.end, WS_END_TLS);
    CHECK_EQ(last_done.result, WS_E_TLS);
    CHECK_EQ(last_done.status, 0);

    /* a handshake that never ends: closed at the request's deadline, no 408 */
    int slow = connect_secure(GET_INDEX, 1000, 1000, 1);
    F.c[slow].hs_stall = 1;
    turns(150);
    CHECK(!F.c[slow].closed);
    CHECK(run_until_closed(slow, 80));
    CHECK_EQ(F.c[slow].out_len, 0);
    CHECK_EQ(last_done.end, WS_END_TLS);
    CHECK_EQ(last_done.result, WS_E_TIMEOUT);

    /* no session can be set up: the socket is closed at once */
    F.session_fail = 1;
    int none = connect_secure(GET_INDEX, 1000, 1000, 1);
    CHECK(run_until_closed(none, 5));
    CHECK_EQ(F.c[none].out_len, 0);
    CHECK_EQ(last_done.result, WS_E_MEMORY);
    F.session_fail = 0;
    CHECK_EQ(server.stats.tls_refused, 3);

    /* a request that never comes after the handshake: 408 over TLS */
    int quiet = connect_secure("", 0, 1000, 1);
    CHECK(run_until_closed(quiet, 300));
    CHECK_EQ(status_of(quiet), 408);
    CHECK(F.c[quiet].handshaken);

    /* a client that stops reading: cut, no close_notify after a cut */
    int stall = connect_secure(GET_BIG, 1000, 512, 1);
    turns(10);
    F.c[stall].tx_cap = 0;
    CHECK(run_until_closed(stall, 5000));
    CHECK_EQ(last_done.end, WS_END_TIMEOUT);
    CHECK_EQ(F.c[stall].notify, 0);
    nothing_left();

    /* the pool full: the busy slot completes the handshake, then 503 */
    fresh_with(1, SECURE, 0);
    int hold = connect_secure(GET_BIG, 1000, 128, 1);
    turns(4);
    int busy = connect_secure(GET_INDEX, 1000, 1000, 3);
    CHECK(run_until_closed(busy, 50));
    CHECK_EQ(status_of(busy), 503);
    CHECK(F.c[busy].handshaken);
    CHECK(run_until_closed(hold, 20000));
    CHECK(served_exactly(hold, 2));
    nothing_left();

    /* stop mid-handshake and mid-transfer: sessions freed, then credentials */
    fresh_with(3, SECURE, 0);
    int x = connect_secure(GET_BIG, 1000, 256, 1);
    int y = connect_secure(GET_INDEX, 1000, 1000, 1);
    F.c[y].hs_stall = 1;
    turns(8);
    CHECK_EQ(F.sessions_open, 2);
    F.stop = 1;
    CHECK_EQ(ws_server_poll(&server), 0);
    CHECK(F.c[x].closed && F.c[y].closed);
    CHECK_EQ(F.sessions_open, 0);
    CHECK_EQ(F.creds_open, 0);
    CHECK_EQ(F.listener_open, 0);
    nothing_left();

    /* both listeners open: they take turns */
    fresh_with(4, PLAIN | SECURE, 0);
    int ids[8];
    for (int i = 0; i < 8; ++i) ids[i] = i < 4 ? connect_client(GET_INDEX, 1000, 100000)
                                               : connect_secure(GET_INDEX, 1000, 100000, 1);
    for (int i = 0; i < 8; ++i) CHECK(run_until_closed(ids[i], 200));
    for (int i = 0; i < 8; ++i) CHECK(served_exactly(ids[i], 0));
    CHECK_EQ(F.taken, 8);
    for (int i = 0; i + 1 < F.taken && i < 6; ++i) CHECK(F.order[i] != F.order[i + 1]);
    CHECK_EQ(server.stats.tls_handshakes, 4);
    ws_server_stop(&server);
    nothing_left();
    CHECK_EQ(F.creds_open, 0);
}

/* random clients, pieces and speeds; every response exact, nothing left */
static void test_random(unsigned seed) {
    srand(seed);
    fresh(4, "send_timeout_ms = 60000\n");
    static const char* reqs[] = {
        "GET /index.html HTTP/1.1\r\nHost: k\r\n\r\n", "GET /site.css HTTP/1.1\r\nHost: k\r\n\r\n",
        "GET /big.html HTTP/1.1\r\nHost: k\r\n\r\n", "GET /empty.html HTTP/1.0\r\nHost: k\r\n\r\n",
    };
    int ids[40], kinds[40];
    for (int round = 0; round < 40; ++round) {
        kinds[round] = rand() % 4;
        ids[round] = connect_client(reqs[kinds[round]], 1 + (uint32_t)(rand() % 64),
                                    256 + (uint32_t)(rand() % 4096));
        turns(rand() % 30);
    }
    for (int i = 0; i < 40; ++i) CHECK(run_until_closed(ids[i], 20000));
    int served = 0, busy = 0;
    for (int i = 0; i < 40; ++i) {
        if (served_exactly(ids[i], kinds[i] == 0 ? 0 : kinds[i] == 1 ? 1 : kinds[i] == 2 ? 2 : 3)) ++served;
        else if (status_of(ids[i]) == 503) ++busy;
        else { printf("FAIL random client %d (kind %d): status %d, %u bytes\n", i, kinds[i], status_of(ids[i]),
                      F.c[ids[i]].out_len); ++failures; }
        ++checks;
    }
    CHECK_EQ(served + busy, 40);
    printf("random clients (seed %u): %d served exactly, %d busy (503), peak %u open\n",
           seed, served, busy, server.stats.peak);
    CHECK_EQ((uint32_t)busy, server.stats.busy);
    CHECK(server.stats.peak <= 5);
    nothing_left();
    ws_server_stop(&server);
}

int main(int argc, char** argv) {
    const unsigned seed = argc > 1 ? (unsigned)strtoul(argv[1], 0, 10) : 618u;
    for (int i = 0; i < FILES; ++i) {
        file_size[i] = i == 0 ? 6000 : i == 1 ? 90 : i == 2 ? BIG : 0;
        file_data[i] = malloc(file_size[i] + 1);
        for (uint32_t k = 0; k < file_size[i]; ++k) file_data[i][k] = (uint8_t)('a' + (k * 7 + k / 513 + i) % 26);
    }
    test_start_refused();
    test_one_request();
    test_concurrent_and_fair();
    test_busy();
    test_request_deadlines();
    test_slow_and_gone();
    test_stop();
    test_accept_limit();
    test_https();
    test_random(seed);
    for (int i = 0; i < CLIENTS; ++i) free(F.c[i].out);
    for (int i = 0; i < FILES; ++i) free(file_data[i]);
    printf("webserver connection service: %d checks, %d failures (seed %u, pool struct %u bytes)\n",
           checks, failures, seed, (unsigned)sizeof(ws_server));
    return failures != 0;
}
