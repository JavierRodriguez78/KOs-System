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
 * The HTTP service itself (#616-#618) and its start/stop/status commands
 * (#622) grow from here. */
#include "gfx_demo_runtime.h"
#include <kos/user_net.h>
#include "webserver/platform/ws_kos_net.h"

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

static ws_kos_net net;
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
        const int32_t r = ws_kos_net_ops.send(&net, h, text + done, len - done, &sent);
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
        const int32_t r = ws_kos_net_ops.recv(&net, c->h, c->line + c->used, LINE_MAX - 1 - c->used, &got);
        if (r == WS_E_AGAIN) {
            if (kos_uptime_ms() - c->started < CLIENT_MS) return 0;
            kos_printf("webserver: connection %u timed out\n", c->number);
            (void)ws_kos_net_ops.close(&net, c->h);
            return 1;
        }
        if (r != WS_OK) {
            kos_printf("webserver: connection %u: %s\n", c->number, error_text(r));
            (void)ws_kos_net_ops.close(&net, c->h);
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
        (void)ws_kos_net_ops.close(&net, c->h);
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
    const int32_t opened = ws_kos_net_ops.listen(&net, address, (uint16_t)port, MAX_CLIENTS, &listener);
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
            const int32_t r = ws_kos_net_ops.accept(&net, listener, &h, 0, 0);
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
        if (clients[k].h >= 0) (void)ws_kos_net_ops.close(&net, clients[k].h);
    (void)ws_kos_net_ops.close(&net, listener);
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
        const int32_t r = ws_kos_net_ops.accept(&net, listener, out, 0, 0);
        if (r != WS_E_AGAIN || kos_uptime_ms() - start >= ms) return r;
        kos_sleep_ms(10);
    }
}

static int32_t recv_within(ws_handle h, char* buf, uint32_t cap, uint32_t* got, uint32_t ms) {
    const uint32_t start = kos_uptime_ms();
    for (;;) {
        const int32_t r = ws_kos_net_ops.recv(&net, h, buf, cap, got);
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
        r = ws_kos_connect(&net, 0x7f000001u, port, &client_end);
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
    ok = ok && ws_kos_net_ops.close(&net, client_end) == WS_OK;
    ok = ok && recv_within(server_end, buf, sizeof(buf), &got, 3000) == WS_OK && got == 0;
    (void)ws_kos_net_ops.close(&net, server_end);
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
    int32_t r = ws_kos_net_ops.listen(&net, 0x7f000001u, p, MAX_CLIENTS, &listener);
    expect(r == WS_OK, "listen on 127.0.0.1");
    if (r != WS_OK) {
        kos_printf("webserver selftest: %s\n", error_text(r));
        return 1;
    }
    expect(ws_kos_net_ops.listen(&net, 0x7f000001u, p, MAX_CLIENTS, &other) == WS_E_IN_USE,
           "a second listener is refused while the first is open");
    expect(ws_kos_connect(&net, 0x0a000202u, p, &stray) == WS_E_DENIED,
           "connect outside 127.0.0.1 is refused");
    expect(ws_kos_connect(&net, 0x7f000001u, (uint16_t)(p == 65535u ? p - 1u : p + 1u), &stray) != WS_OK,
           "connect to a port nobody listens on fails");
    expect(exchange(listener, p, "Q1"), "first exchange, then end of stream");
    expect(exchange(listener, p, "Q2"), "second exchange on the same listener");
    /* No client: the accept stays queued; closing the listener revokes it */
    ws_handle none;
    expect(accept_within(listener, &none, 300) == WS_E_AGAIN, "accept waits while nobody connects");
    expect(ws_kos_net_ops.close(&net, listener) == WS_OK, "close the listener with an accept queued");
    expect(ws_kos_connect(&net, 0x7f000001u, p, &stray) != WS_OK, "nothing listens after close");
    /* The worker may still be tearing the old listener down */
    r = WS_E_AGAIN;
    for (int tries = 0; tries < 50 && r != WS_OK; ++tries) {
        r = ws_kos_net_ops.listen(&net, 0x7f000001u, p, MAX_CLIENTS, &listener);
        if (r != WS_OK) kos_sleep_ms(20);
    }
    expect(r == WS_OK, "rebind the same port");
    expect(r == WS_OK && exchange(listener, p, "Q3"), "exchange after rebind");
    if (r == WS_OK) (void)ws_kos_net_ops.close(&net, listener);
    kos_printf("webserver selftest: %s\n", checks_failed ? "FAIL" : "PASS");
    return checks_failed ? 1 : 0;
}

int main(void) {
    const int argc = kos_argc();
    const char* argv[8];
    if (argc < 1 || argc > 8) return 1;
    for (int i = 0; i < argc; ++i) {
        argv[i] = (const char*)kos_argv(i);
        if (!argv[i]) return 1;
    }
    ws_kos_net_init(&net, &kos_sys);
    if (argc >= 2 && eq(argv[1], "listen")) return run_listen(argc, argv);
    if (argc >= 2 && eq(argv[1], "selftest")) return run_selftest(argc, argv);
    kos_printf("Usage: webserver listen [loopback|lan|all] [PORT] [COUNT 1-4]\n"
               "       webserver selftest [PORT]\n"
               "Reference listener of the web server (#615); the HTTP service comes next.\n");
    return argc >= 2 && (eq(argv[1], "--help") || eq(argv[1], "-h")) ? 0 : 1;
}
