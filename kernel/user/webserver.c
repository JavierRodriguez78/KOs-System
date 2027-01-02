/* webserver (/bin/webserver.uelf): the web server's Ring 3 program.
 *
 * #615 gives it authorized TCP listening in the normal image: the kernel
 * grants the TcpWebServer role to this verified image only
 * (kernel/docs/tcp-server-listen.md). This first form is the reference
 * server of that listener, on the engine's socket adapter (ws_kos_net):
 *
 *   webserver listen [loopback|lan|all] [PORT] [COUNT]
 *       listens (127.0.0.1 by default, port 8080), answers COUNT
 *       connections (1-4, default 2; all may be open at once) with one line
 *       each, closes the listener and exits. lan and all are root's and
 *       reach the local network; ports under 1024 are root's, 80 and 443 only.
 *   webserver selftest [PORT]
 *       loopback checks of the listener: a busy port, a refused address,
 *       two exchanges, end of stream, a cancelled accept and a rebind.
 *
 *   webserver serve [ROOT] [loopback|lan|all] [PORT] [--https [--cert NAME]] [--stop-after N]
 *       the read-only HTTP service (#617, kernel/docs/webserver-static.md):
 *       .html/.htm/.css from ROOT (default /home/users/<uid>/www), several
 *       connections at once with bounded buffers and deadlines (#618,
 *       ws_server.h), until Ctrl+C or N finished connections. --https
 *       serves over TLS 1.3 instead (#619, kernel/docs/webserver-tls.md;
 *       port 8443 by default) with the laboratory credentials NAME.
 *
 * The start/stop/status commands (#622) grow from here. */
#include "gfx_demo_runtime.h"
#include <kos/user_net.h>
#include <kos/user_system.h>
#include "webserver/platform/ws_kos_fs.h"
#include "webserver/ws_http.h"
#include "webserver/ws_server.h"
#include "webserver/ws_static.h"
#include "webserver/tls/ws_kos_tls.h"

static int32_t sys_listen(uint32_t a, uint32_t p) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_LISTEN_IPV4), p, a, 0);
}
static int32_t sys_connect(uint32_t a, uint32_t p, uint32_t ms) { return kos_tcp_connect_ipv4(a, p, ms); }
static int32_t sys_accept(uint32_t l, uint32_t ms) { return kos_tcp_local_accept(l, ms); }
static int32_t sys_read(uint32_t s, uint32_t ms, uint32_t n) { return kos_tcp_read(s, ms, n); }
static int32_t sys_write(uint32_t s, const void* b, uint32_t n) { return kos_tcp_write(s, b, n); }
static int32_t sys_poll(uint32_t h, kos_user_tcp_result_t* out) { return kos_tcp_poll(h, out); }
static int32_t sys_close(uint32_t h) { return kos_tcp_close(h); }
static int32_t sys_cancel(uint32_t h) { return kos_tcp_cancel(h); }
static void sys_sleep(uint32_t ms) { kos_sleep_ms(ms); }
static const ws_kos_sys kos_sys = {
    sys_listen, sys_connect, sys_accept, sys_read, sys_write, sys_poll, sys_close, sys_cancel, sys_sleep
};

static int32_t call3(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static int32_t fs_open(const char* path, uint32_t mode, uint32_t root) {
    return call3(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)path, mode, root);
}
static int32_t fs_read_at(uint32_t h, uint32_t offset, void* buf, uint32_t len, uint32_t* size) {
    kos_user_read_at_t req = { offset, (uint32_t)(uintptr_t)buf, len, 0 };
    const int32_t r = call3(KOS_SC_FILE_READ_AT, h, (uint32_t)(uintptr_t)&req, sizeof req);
    if (r >= 0) *size = req.file_size;
    return r;
}
static int32_t fs_close(uint32_t h) { return call3(KOS_SC_FILE_CLOSE, h, 0, 0); }
static const ws_kos_fs_sys kos_fs_sys = { fs_open, fs_read_at, fs_close };

static ws_kos_platform plat;
enum { MAX_CLIENTS = 4, LINE_MAX = 200, IDLE_MS = 60000, CLIENT_MS = 10000 };

static int eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int parse_u32(const char* s, uint32_t max, uint32_t* out) {
    uint32_t v = 0;
    if (!s || !*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10u + (uint32_t)(*s - '0');
        if (v > max) return 0;
    }
    *out = v;
    return 1;
}

static const char* error_text(int32_t e) {
    switch (e) {
    case WS_E_DENIED: return "not allowed (the address, port or user is not authorized)";
    case WS_E_IN_USE: return "that address and port already listen";
    case WS_E_ADDRESS: return "no usable network address";
    case WS_E_FULL: return "too many connections";
    case WS_E_TIMEOUT: return "no answer in time";
    case WS_E_IO: return "connection failed or reset";
    case WS_E_INVALID: return "invalid request";
    case WS_E_ADAPTER: return "TCP listening is not available in this system image";
    case WS_E_TLS: return "TLS refused";
    case WS_E_MEMORY: return "out of memory";
    default: return "failed";
    }
}

static void print_ip(uint32_t ip) {
    kos_printf("%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255u, (ip >> 8) & 255u, ip & 255u);
}

static int32_t send_all(ws_handle h, const char* text, uint32_t len) {
    uint32_t done = 0;
    for (int tries = 0; done < len && tries < 200; ++tries) {
        uint32_t sent = 0;
        const int32_t r = ws_kos_net_ops.send(&plat.net, h, text + done, len - done, &sent);
        if (r == WS_E_AGAIN) { kos_sleep_ms(10); continue; }
        if (r != WS_OK) return r;
        done += sent;
    }
    return done == len ? WS_OK : WS_E_TIMEOUT;
}

/* ---- webserver listen ---- */
typedef struct {
    ws_handle h;
    uint32_t started, used, number;
    char line[LINE_MAX];
} client;

static uint32_t format_reply(char* out, uint32_t cap, uint32_t number, const char* line, uint32_t len) {
    const int n = snprintf(out, cap, "KOS-WS %u ", number);
    uint32_t at = n > 0 ? (uint32_t)n : 0;
    /* The client's line back, with anything unprintable shown as '.' */
    for (uint32_t i = 0; i < len && at + 2 < cap; ++i)
        out[at++] = line[i] >= ' ' && line[i] <= '~' ? line[i] : '.';
    out[at++] = '\n';
    return at;
}

/* Reads until a newline, LINE_MAX bytes or end of stream, then answers.
 * 1 when the client is done (answered, failed or timed out). */
static int serve(client* c) {
    for (;;) {
        uint32_t got = 0;
        const int32_t r = ws_kos_net_ops.recv(&plat.net, c->h, c->line + c->used, LINE_MAX - 1 - c->used, &got);
        if (r == WS_E_AGAIN) {
            if (kos_uptime_ms() - c->started < CLIENT_MS) return 0;
            kos_printf("webserver: connection %u timed out\n", c->number);
            (void)ws_kos_net_ops.close(&plat.net, c->h);
            return 1;
        }
        if (r != WS_OK) {
            kos_printf("webserver: connection %u: %s\n", c->number, error_text(r));
            (void)ws_kos_net_ops.close(&plat.net, c->h);
            return 1;
        }
        c->used += got;
        uint32_t len = c->used;
        int complete = got == 0 || c->used == LINE_MAX - 1;
        for (uint32_t i = 0; i < c->used; ++i)
            if (c->line[i] == '\n') { len = i; complete = 1; break; }
        if (!complete) continue;
        if (len && c->line[len - 1] == '\r') --len;
        char reply[LINE_MAX + 24];
        const uint32_t n = format_reply(reply, sizeof(reply), c->number, c->line, len);
        const int32_t sent = send_all(c->h, reply, n);
        (void)ws_kos_net_ops.close(&plat.net, c->h);
        if (sent == WS_OK) kos_printf("webserver: connection %u answered (%u bytes in)\n", c->number, len);
        else kos_printf("webserver: connection %u: %s\n", c->number, error_text(sent));
        return 1;
    }
}

static int run_listen(int argc, const char* const* argv) {
    uint32_t scope = WS_EXPOSE_LOOPBACK, port = 8080, count = 2;
    int i = 2;
    if (i < argc && (eq(argv[i], "loopback") || eq(argv[i], "lan") || eq(argv[i], "all"))) {
        scope = eq(argv[i], "lan") ? WS_EXPOSE_LAN : eq(argv[i], "all") ? WS_EXPOSE_ALL : WS_EXPOSE_LOOPBACK;
        ++i;
    }
    if (i < argc && !parse_u32(argv[i++], 65535u, &port)) port = 0;
    if (i < argc && !parse_u32(argv[i++], MAX_CLIENTS, &count)) count = 0;
    if (i < argc || !port || !count) {
        kos_printf("Usage: webserver listen [loopback|lan|all] [PORT] [COUNT 1-4]\n");
        return 1;
    }
    uint32_t address = 0x7f000001u;
    if (scope == WS_EXPOSE_LAN) {
        kos_user_net_info_t info = {0};
        info.size = sizeof(info);
        if (kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_NET_INFO),
                              (uintptr_t)&info, sizeof(info), 0) != KOS_SC_OK || !info.ip) {
            kos_printf("webserver: no IPv4 address on the network interface\n");
            return 1;
        }
        address = info.ip;
    } else if (scope == WS_EXPOSE_ALL) {
        address = 0;
    }
    ws_handle listener;
    const int32_t opened = ws_kos_net_ops.listen(&plat.net, address, (uint16_t)port, MAX_CLIENTS, &listener);
    if (opened != WS_OK) {
        kos_printf("webserver: cannot listen on ");
        print_ip(address);
        kos_printf(":%u: %s\n", port, error_text(opened));
        return 1;
    }
    kos_printf("webserver: listening on ");
    print_ip(address);
    kos_printf(":%u (%s) for %u connection%s\n", port,
               scope == WS_EXPOSE_LAN ? "lan" : scope == WS_EXPOSE_ALL ? "all" : "loopback",
               count, count == 1 ? "" : "s");
    if (scope != WS_EXPOSE_LOOPBACK)
        kos_printf("webserver: warning: reachable from the local network, not only this computer\n");
    client clients[MAX_CLIENTS];
    uint32_t accepted = 0, finished = 0, idle = kos_uptime_ms();
    int status = 0;
    for (uint32_t k = 0; k < MAX_CLIENTS; ++k) clients[k].h = -1;
    while (finished < count) {
        int progress = 0;
        if (accepted < count) {
            ws_handle h;
            const int32_t r = ws_kos_net_ops.accept(&plat.net, listener, &h, 0, 0);
            if (r == WS_OK) {
                for (uint32_t k = 0; k < MAX_CLIENTS; ++k) {
                    if (clients[k].h >= 0) continue;
                    clients[k].h = h;
                    clients[k].started = kos_uptime_ms();
                    clients[k].used = 0;
                    clients[k].number = ++accepted;
                    break;
                }
                kos_printf("webserver: connection %u accepted\n", accepted);
                progress = 1;
            } else if (r != WS_E_AGAIN && r != WS_E_FULL) {
                kos_printf("webserver: accept: %s\n", error_text(r));
                status = 1;
                break;
            }
        }
        for (uint32_t k = 0; k < MAX_CLIENTS; ++k) {
            if (clients[k].h < 0 || !serve(&clients[k])) continue;
            clients[k].h = -1;
            ++finished;
            progress = 1;
        }
        if (progress) idle = kos_uptime_ms();
        else if (kos_uptime_ms() - idle >= IDLE_MS) {
            kos_printf("webserver: no connection for %u s, stopping\n", IDLE_MS / 1000u);
            status = 1;
            break;
        }
        else kos_sleep_ms(10);
    }
    for (uint32_t k = 0; k < MAX_CLIENTS; ++k)
        if (clients[k].h >= 0) (void)ws_kos_net_ops.close(&plat.net, clients[k].h);
    (void)ws_kos_net_ops.close(&plat.net, listener);
    kos_printf("webserver: stopped, listener closed (%u answered)\n", finished);
    return status;
}

/* ---- webserver selftest ---- */
static int checks_failed;
static void expect(int ok, const char* what) {
    kos_printf("webserver selftest: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++checks_failed;
}

static int32_t accept_within(ws_handle listener, ws_handle* out, uint32_t ms) {
    const uint32_t start = kos_uptime_ms();
    for (;;) {
        const int32_t r = ws_kos_net_ops.accept(&plat.net, listener, out, 0, 0);
        if (r != WS_E_AGAIN || kos_uptime_ms() - start >= ms) return r;
        kos_sleep_ms(10);
    }
}

static int32_t recv_within(ws_handle h, char* buf, uint32_t cap, uint32_t* got, uint32_t ms) {
    const uint32_t start = kos_uptime_ms();
    for (;;) {
        const int32_t r = ws_kos_net_ops.recv(&plat.net, h, buf, cap, got);
        if (r != WS_E_AGAIN || kos_uptime_ms() - start >= ms) return r;
        kos_sleep_ms(10);
    }
}

static int exchange(ws_handle listener, uint16_t port, const char* word) {
    ws_handle client_end, server_end;
    char buf[32];
    uint32_t got = 0, len = 0;
    while (word[len]) ++len;
    /* One outgoing stream per process: the last one may still be closing */
    int32_t r = WS_E_FULL;
    for (int tries = 0; tries < 50 && r == WS_E_FULL; ++tries) {
        r = ws_kos_connect(&plat.net, 0x7f000001u, port, &client_end);
        if (r == WS_E_FULL) kos_sleep_ms(20);
    }
    if (r != WS_OK) return 0;
    int ok = accept_within(listener, &server_end, 3000) == WS_OK;
    ok = ok && send_all(client_end, word, len) == WS_OK;
    ok = ok && recv_within(server_end, buf, sizeof(buf), &got, 3000) == WS_OK && got == len;
    for (uint32_t i = 0; ok && i < len; ++i) ok = buf[i] == word[i];
    ok = ok && send_all(server_end, "R", 1) == WS_OK;
    ok = ok && recv_within(client_end, buf, sizeof(buf), &got, 3000) == WS_OK && got == 1 && buf[0] == 'R';
    /* The client ends with FIN; the server end reads the end of stream */
    ok = ok && ws_kos_net_ops.close(&plat.net, client_end) == WS_OK;
    ok = ok && recv_within(server_end, buf, sizeof(buf), &got, 3000) == WS_OK && got == 0;
    (void)ws_kos_net_ops.close(&plat.net, server_end);
    return ok;
}

static int run_selftest(int argc, const char* const* argv) {
    uint32_t port = 8080;
    if (argc > 3 || (argc == 3 && (!parse_u32(argv[2], 65535u, &port) || port < 1024u))) {
        kos_printf("Usage: webserver selftest [PORT 1024-65535]\n");
        return 1;
    }
    const uint16_t p = (uint16_t)port;
    ws_handle listener, other, stray;
    int32_t r = ws_kos_net_ops.listen(&plat.net, 0x7f000001u, p, MAX_CLIENTS, &listener);
    expect(r == WS_OK, "listen on 127.0.0.1");
    if (r != WS_OK) {
        kos_printf("webserver selftest: %s\n", error_text(r));
        return 1;
    }
    expect(ws_kos_net_ops.listen(&plat.net, 0x7f000001u, p, MAX_CLIENTS, &other) == WS_E_IN_USE,
           "a second listener is refused while the first is open");
    expect(ws_kos_connect(&plat.net, 0x0a000202u, p, &stray) == WS_E_DENIED,
           "connect outside 127.0.0.1 is refused");
    expect(ws_kos_connect(&plat.net, 0x7f000001u, (uint16_t)(p == 65535u ? p - 1u : p + 1u), &stray) != WS_OK,
           "connect to a port nobody listens on fails");
    expect(exchange(listener, p, "Q1"), "first exchange, then end of stream");
    expect(exchange(listener, p, "Q2"), "second exchange on the same listener");
    /* No client: the accept stays queued; closing the listener revokes it */
    ws_handle none;
    expect(accept_within(listener, &none, 300) == WS_E_AGAIN, "accept waits while nobody connects");
    expect(ws_kos_net_ops.close(&plat.net, listener) == WS_OK, "close the listener with an accept queued");
    expect(ws_kos_connect(&plat.net, 0x7f000001u, p, &stray) != WS_OK, "nothing listens after close");
    /* The worker may still be tearing the old listener down */
    r = WS_E_AGAIN;
    for (int tries = 0; tries < 50 && r != WS_OK; ++tries) {
        r = ws_kos_net_ops.listen(&plat.net, 0x7f000001u, p, MAX_CLIENTS, &listener);
        if (r != WS_OK) kos_sleep_ms(20);
    }
    expect(r == WS_OK, "rebind the same port");
    expect(r == WS_OK && exchange(listener, p, "Q3"), "exchange after rebind");
    if (r == WS_OK) (void)ws_kos_net_ops.close(&plat.net, listener);
    kos_printf("webserver selftest: %s\n", checks_failed ? "FAIL" : "PASS");
    return checks_failed ? 1 : 0;
}


/* ---- webserver serve: the HTTP service (#617, #618) ----
 * The engine's connection service (ws_server) runs the connections: up to
 * SERVE_CONNECTIONS at once, one more answering 503 while they are all
 * busy, every request parsed (#616), routed to the static module and
 * streamed back one buffer at a time with its deadlines. Files come only
 * through the kernel's read-only web root (ws_kos_fs). Runs until Ctrl+C,
 * or with --stop-after N until it has accepted N connections and finished
 * them (then it stops cleanly and reports what it served and that nothing
 * is left open). */

static uint64_t clock_ms(void* ctx) { (void)ctx; return kos_uptime_ms(); }
static int32_t clock_utc(void* ctx, int64_t* out) {
    (void)ctx;
    kos_user_utc_info_t utc;
    if (call3(KOS_SC_TRUSTED_UTC, (uint32_t)(uintptr_t)&utc, sizeof utc, 0) != KOS_SC_OK ||
        utc.status != KOS_UTC_TRUSTED)
        return WS_E_ADAPTER;        /* no trusted time: no Date header */
    *out = (int64_t)utc.unix_seconds;
    return WS_OK;
}
static int32_t entropy_fill(void* ctx, void* buf, uint32_t length) {
    (void)ctx;
    uint8_t* b = (uint8_t*)buf;
    while (length) {
        const uint32_t n = length < KOS_SC_ENTROPY_MAX ? length : KOS_SC_ENTROPY_MAX;
        if (call3(KOS_SC_ENTROPY, (uint32_t)(uintptr_t)b, n, 0) != KOS_SC_OK) return WS_E_ADAPTER;
        b += n;
        length -= n;
    }
    return WS_OK;
}
static const ws_clock_ops kos_clock = { clock_ms, clock_utc };
static const ws_entropy_ops kos_entropy = { entropy_fill };

/* SERVE_CONNECTIONS + the busy slot = the kernel's stream slots for this
 * role (tcp_server::StreamSlots), so the 503 always has a socket.
 * The pauses: whenever a turn did nothing. Polling without them keeps this
 * process always runnable, and a kernel service that has used up its time
 * slice (the network worker busy waiting for a DNS answer) then gets the
 * CPU only rarely: on one CPU no packet arrives for minutes. With
 * connections open the pause is shorter, so a write the TCP worker has
 * answered (it runs every 10 ms) is followed by the next one sooner. */
enum { SERVE_CONNECTIONS = 3, SERVE_IDLE_MS = 10, SERVE_ACTIVE_MS = 2 };
static ws_engine engine;
static ws_static_state static_state;
static ws_server server;
static uint8_t arena[SERVE_CONNECTIONS * (WS_BUFFER_DEF + WS_HEADER_BYTES_DEF)];
static uint32_t files_open;

/* The file calls, counted: every handle the kernel gives must come back */
static int32_t counted_open(const char* path, uint32_t mode, uint32_t root) {
    const int32_t h = fs_open(path, mode, root);
    if (h > 0) ++files_open;
    return h;
}
static int32_t counted_close(uint32_t h) {
    const int32_t r = fs_close(h);
    if (r == KOS_SC_OK && files_open) --files_open;
    return r;
}
static const ws_kos_fs_sys counted_fs_sys = { counted_open, fs_read_at, counted_close };

static int32_t lan_address(uint32_t* out) {
    kos_user_net_info_t info = {0};
    info.size = sizeof(info);
    if (call3(KOS_SC_NET_INFO, (uint32_t)(uintptr_t)&info, sizeof(info), 0) != KOS_SC_OK || !info.ip)
        return WS_E_ADDRESS;
    *out = info.ip;
    return WS_OK;
}

/* ---- HTTPS (#619): laboratory credentials ----
 * Until the protected certificate store (#620), `--https --cert NAME` reads
 * NAME.crt (the chain, PEM or DER, leaf first) and NAME.key from the
 * caller's own TLS_LAB folder: outside every publishable root, readable by
 * that user's programs only, and said so when the server starts. The key
 * bytes go straight to the TLS adapter, which parses and wipes them; they
 * are never printed. */
#define TLS_LAB "tls-lab"
static uint32_t lab_uid;

static int32_t lab_read(const char* name, const char* ext, uint8_t* buf, uint32_t cap, uint32_t* len) {
    char path[96];
    snprintf(path, sizeof path, "/home/users/%u/" TLS_LAB "/%s.%s", lab_uid, name, ext);
    int32_t fd = KOS_SC_E_AGAIN;
    for (int tries = 0; tries < 64 && fd == KOS_SC_E_AGAIN; ++tries) {
        fd = call3(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)path, KOS_SC_OPEN_READ, 0);
        if (fd == KOS_SC_E_AGAIN) kos_sleep_ms(1);
    }
    if (fd < 0) return fd == KOS_SC_E_NOT_FOUND ? WS_E_NOT_FOUND : WS_E_FORBIDDEN;
    uint32_t n = 0;
    int32_t r = WS_OK;
    for (int idle = 0; idle < 64;) {
        const uint32_t want = cap - n < KOS_SC_IO_BYTES ? cap - n : KOS_SC_IO_BYTES;
        if (!want) { r = WS_E_TOO_LONG; break; }
        const int32_t got = call3(KOS_SC_FILE_READ, (uint32_t)fd, (uint32_t)(uintptr_t)(buf + n), want);
        if (got == KOS_SC_E_AGAIN) { ++idle; kos_sleep_ms(1); continue; }
        if (got < 0) { r = WS_E_IO; break; }
        if (got == 0) break;
        n += (uint32_t)got;
    }
    (void)call3(KOS_SC_FILE_CLOSE, (uint32_t)fd, 0, 0);
    *len = n;
    return r;
}
static int32_t lab_load(void* ctx, const char* name, uint8_t* cert, uint32_t cert_cap, uint32_t* cert_len,
                        uint8_t* key, uint32_t key_cap, uint32_t* key_len) {
    (void)ctx;
    int32_t r = lab_read(name, "crt", cert, cert_cap, cert_len);
    if (r == WS_OK) r = lab_read(name, "key", key, key_cap, key_len);
    return r;
}

static const char* end_reason(const ws_conn_result* r) {
    switch (r->result) {
    case WS_E_TIMEOUT: return "handshake too slow";
    case WS_E_IO: return "the client left";
    case WS_E_FULL: case WS_E_MEMORY: return "no TLS session free";
    default: return "refused: not TLS 1.3, or malformed";
    }
}

static void on_done(void* ctx, const ws_conn_result* r) {
    (void)ctx;
    switch (r->end) {
    case WS_END_DONE:
        if (r->busy) kos_printf("webserver: connection %u: 503, all %u busy\n", r->number, (unsigned)SERVE_CONNECTIONS);
        else if (r->status >= 400 && r->result != WS_OK)
            kos_printf("webserver: request %u: %u (%s), %u body bytes\n", r->number, r->status,
                       ws_result_name(r->result), (uint32_t)r->body);
        else kos_printf("webserver: request %u: %u, %u body bytes\n", r->number, r->status, (uint32_t)r->body);
        break;
    case WS_END_SILENT:
        break;                      /* nothing was asked */
    case WS_END_STOPPED:
        kos_printf("webserver: connection %u: stopped after %u body bytes\n", r->number, (uint32_t)r->body);
        break;
    case WS_END_TLS:
        kos_printf("webserver: connection %u: no TLS (%s)\n", r->number, end_reason(r));
        break;
    default:
        kos_printf("webserver: connection %u: %u cut short (%s) after %u body bytes\n", r->number, r->status,
                   r->end == WS_END_GONE ? "the client left" : r->end == WS_END_TIMEOUT ? "too slow" :
                   "file read failed", (uint32_t)r->body);
        break;
    }
}

static uint32_t sockets_open(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < WS_KOS_HANDLES; ++i)
        if (plat.net.conns[i].kind != WS_KOS_FREE) ++n;
    return n;
}

static uint32_t jobs_open(void) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < WS_STATIC_JOBS; ++i)
        if (static_state.jobs[i].used) ++n;
    return n;
}

#define SERVE_USAGE "Usage: webserver serve [ROOT] [loopback|lan|all] [PORT] [--https [--cert NAME]] [--stop-after N]\n"

static int run_serve(int argc, const char* const* argv) {
    char root[WS_ROOT_MAX + 1] = "";
    char cert[WS_NAME_MAX + 1] = "server";
    uint32_t scope = WS_EXPOSE_LOOPBACK, port = 0, stop_after = 0, https = 0;
    for (int i = 2; i < argc; ++i) {
        if (argv[i][0] == '/' && !root[0]) {
            uint32_t n = 0;
            while (argv[i][n] && n < WS_ROOT_MAX) { root[n] = argv[i][n]; ++n; }
            if (argv[i][n]) { kos_printf("webserver: the content root is too long\n"); return 1; }
            root[n] = 0;
        } else if (eq(argv[i], "loopback") || eq(argv[i], "lan") || eq(argv[i], "all")) {
            scope = eq(argv[i], "lan") ? WS_EXPOSE_LAN : eq(argv[i], "all") ? WS_EXPOSE_ALL : WS_EXPOSE_LOOPBACK;
        } else if (eq(argv[i], "--stop-after") && i + 1 < argc && parse_u32(argv[i + 1], 1000000u, &stop_after) &&
                   stop_after) {
            ++i;
        } else if (eq(argv[i], "--https")) {
            https = 1;
        } else if (eq(argv[i], "--cert") && i + 1 < argc) {
            /* the configuration checks the name: letters, digits, - and _ */
            uint32_t n = 0;
            while (argv[i + 1][n] && n < WS_NAME_MAX) { cert[n] = argv[i + 1][n]; ++n; }
            if (argv[i + 1][n]) { kos_printf("webserver: the certificate name is too long\n"); return 1; }
            cert[n] = 0;
            ++i;
        } else if (!parse_u32(argv[i], 65535u, &port) || !port) {
            kos_printf(SERVE_USAGE);
            return 1;
        }
    }
    if (!port) port = https ? 8443 : 8080;
    kos_user_process_info_t me;
    if (call3(KOS_SC_PROCESS_INFO, (uint32_t)(uintptr_t)&me, sizeof me, 0) != KOS_SC_OK) return 1;
    if (!root[0]) snprintf(root, sizeof root, "/home/users/%u/www", me.uid);
    lab_uid = me.uid;
    if (https) {
        /* never publish the credentials' own folder */
        char lab[48];
        const int n = snprintf(lab, sizeof lab, "/home/users/%u/" TLS_LAB, me.uid);
        int same = 1;
        for (int k = 0; k < n && same; ++k) same = root[k] == lab[k];
        if (same && (root[n] == 0 || root[n] == '/')) {
            kos_printf("webserver: %s holds TLS keys and may not be published\n", lab);
            return 1;
        }
    }
    uint32_t address = WS_LOOPBACK_ADDR;
    if (scope == WS_EXPOSE_LAN && lan_address(&address) != WS_OK) {
        kos_printf("webserver: no IPv4 address on the network interface\n");
        return 1;
    }
    if (scope == WS_EXPOSE_ALL) address = 0;
    ws_kos_fs_init(&plat.fs, &counted_fs_sys);
    static char text[512];
    snprintf(text, sizeof text,
             "format = kos-webserver 1\nroot = %s\nlisten = %u.%u.%u.%u\nexpose = %s\n"
             "http = %s\nhttps = %s\n%s = %u\ncertificate = %s\nprivileged_ports = %s\nmax_connections = %u\n",
             root, address >> 24, (address >> 16) & 255u, (address >> 8) & 255u, address & 255u,
             scope == WS_EXPOSE_LAN ? "lan" : scope == WS_EXPOSE_ALL ? "all" : "loopback",
             https ? "off" : "on", https ? "on" : "off", https ? "https_port" : "http_port", port,
             cert, port < 1024 ? "allow" : "deny", (unsigned)SERVE_CONNECTIONS);
    /* one listener at a time in the kernel (tcp_server): HTTP or HTTPS */
    const ws_kos_tls_source lab = { lab_load, 0 };
    if (https) (void)ws_kos_tls_setup(&ws_kos_net_ops, &plat.net, &lab);
    const ws_platform platform = { WS_PLATFORM_ABI, &plat, &ws_kos_net_ops, &ws_kos_fs_ops,
                                   &kos_clock, &kos_entropy, https ? &ws_kos_tls_ops : 0, 0, 0,
                                   arena, sizeof arena };
    ws_handler handler;
    ws_static_handler(&handler, &static_state);
    ws_diag diag = { 0, 0, 0 };
    int32_t r = ws_engine_init(&engine, &platform);
    if (r == WS_OK) r = ws_engine_register_handler(&engine, &handler);
    if (r == WS_OK) r = ws_engine_load_text(&engine, text, strlen(text), &diag);
    if (r != WS_OK) {
        kos_printf("webserver: configuration refused: %s (%s)\n", ws_result_name(r), ws_field_name(diag.field));
        return 1;
    }
    r = ws_engine_start(&engine);
    if (r != WS_OK && engine.last_field == WS_F_CERTIFICATE) {
        kos_printf("webserver: no HTTPS with certificate %s:\nwebserver: %s\n", cert,
                   ws_kos_tls_reason_text(ws_kos_tls_reason()));
        if (ws_kos_tls_reason() == WS_KOS_TLS_NO_CREDENTIALS)
            kos_printf("webserver: they go in /home/users/%u/" TLS_LAB "/%s.crt and .key\n", me.uid, cert);
        kos_printf("webserver: nothing is served\n");
        return 1;
    }
    if (r != WS_OK) {
        kos_printf("webserver: cannot serve %s: %s (%s)\n", root,
                   r == WS_E_NOT_FOUND ? "no such folder" : r == WS_E_FORBIDDEN ? "that folder may not be published" :
                   error_text(r), ws_field_name(engine.last_field));
        return 1;
    }
    r = ws_server_start(&server, &engine, on_done, 0);
    if (r != WS_OK) {
        kos_printf("webserver: cannot start the connections: %s\n", ws_result_name(r));
        ws_engine_stop(&engine);
        return 1;
    }
    kos_printf("webserver: serving %s on %s://", root, https ? "https" : "http");
    print_ip(address);
    kos_printf(":%u/ (%s), read only, %u connections at once; Ctrl+C stops\n", port,
               scope == WS_EXPOSE_LAN ? "lan" : scope == WS_EXPOSE_ALL ? "all" : "loopback",
               (unsigned)SERVE_CONNECTIONS);
    if (https)
        kos_printf("webserver: TLS 1.3 only, certificate %s\n"
                   "webserver: laboratory credentials: a plain file, not a protected store\n", cert);
    if (scope != WS_EXPOSE_LOOPBACK)
        kos_printf("webserver: warning: this site is reachable from the local network\n");
    /* how much of the time the loop slept: the CPU left to everything else */
    const uint32_t since = kos_uptime_ms();
    uint32_t asleep = 0;
    server.accept_limit = stop_after;       /* then the last ones finish */
    while (ws_server_running(&server)) {
        if (stop_after && server.stats.accepted >= stop_after && !server.stats.open) break;
        if (server.accept_failed) {
            kos_printf("webserver: listener stopped: %s\n", error_text(server.listener_error));
            break;
        }
        if (!ws_server_poll(&server)) {
            const uint32_t before = kos_uptime_ms();
            kos_sleep_ms(server.stats.open ? SERVE_ACTIVE_MS : SERVE_IDLE_MS);
            asleep += kos_uptime_ms() - before;
        }
    }
    const ws_server_stats st = server.stats;
    ws_server_stop(&server);
    kos_printf("webserver: stopped: %u connections, %u responses (%u 2xx, %u 4xx, %u 5xx, %u busy), "
               "%u timeouts, %u left early, peak %u open, %u body bytes\n",
               st.accepted, st.responses, st.status_2xx, st.status_4xx, st.status_5xx, st.busy,
               st.timeouts, st.gone, st.peak, (uint32_t)st.body_bytes);
    if (https)
        kos_printf("webserver: TLS: %u handshakes, %u connections without TLS\n", st.tls_handshakes, st.tls_refused);
    const uint32_t wall = kos_uptime_ms() - since;
    /* 32-bit arithmetic only: i386 Ring 3 has no 64-bit division */
    kos_printf("webserver: loop asleep %u%% of %u s\n", wall >= 100u ? asleep / (wall / 100u) : 100u,
               wall / 1000u);
    const uint32_t sockets = sockets_open(), jobs = jobs_open();
    const uint32_t sessions = ws_kos_tls_sessions_open(), creds = ws_kos_tls_credentials_open();
    kos_printf("webserver: released: %u sockets, %u files, %u jobs still open\n", sockets, files_open, jobs);
    if (https) kos_printf("webserver: released TLS: %u sessions, %u credentials still open\n", sessions, creds);
    return sockets || files_open || jobs || sessions || creds || server.accept_failed ? 1 : 0;
}

int main(void) {
    const int argc = kos_argc();
    const char* argv[12];
    if (argc < 1 || argc > 12) return 1;
    for (int i = 0; i < argc; ++i) {
        argv[i] = (const char*)kos_argv(i);
        if (!argv[i]) return 1;
    }
    ws_kos_net_init(&plat.net, &kos_sys);
    ws_kos_fs_init(&plat.fs, &kos_fs_sys);
    if (argc >= 2 && eq(argv[1], "listen")) return run_listen(argc, argv);
    if (argc >= 2 && eq(argv[1], "selftest")) return run_selftest(argc, argv);
    if (argc >= 2 && eq(argv[1], "serve")) return run_serve(argc, argv);
    kos_printf(SERVE_USAGE
               "       webserver listen [loopback|lan|all] [PORT] [COUNT 1-4]\n"
               "       webserver selftest [PORT]\n"
               "serve publishes ROOT (default /home/users/<uid>/www) read only:\n"
               ".html, .htm and .css, over HTTP/1.1, until Ctrl+C (or N connections).\n"
               "--https: over TLS 1.3 only (port 8443), certificate NAME (default server)\n"
               "from /home/users/<uid>/" TLS_LAB "/NAME.crt and NAME.key (laboratory, until #620).\n");
    return argc >= 2 && (eq(argv[1], "--help") || eq(argv[1], "-h")) ? 0 : 1;
}
