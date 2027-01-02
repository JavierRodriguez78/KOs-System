/* Host harness of the web server's HTTPS (#619, tools/webserver_tls_host_test.py):
 * the real engine, connection service (ws_server), static handler and TLS
 * adapter (kernel/user/webserver/tls/ws_kos_tls.c) on Mbed TLS built with
 * the server profile, over non-blocking POSIX sockets and a host folder.
 * Only the platform underneath is the host's: sockets, files, clocks and
 * the entropy driver (which WS_TLS_NO_ENTROPY=1 makes fail).
 *
 * usage: ws_tls_host_server PORT SITE_DIR CRED_DIR NAME [STOP_AFTER]
 * Prints READY PORT once serving, or REFUSED <result> <reason> and exits 2.
 * Each finished connection: DONE number end status result secure body.
 * At the end: SUMMARY with the counters and what is still open. */
#define _GNU_SOURCE
#include "ws_server.h"
#include "ws_static.h"
#include "tls/ws_kos_tls.h"
#include <mbedtls/platform.h>
#include <psa/crypto.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop_flag;
static int sockets_open, files_open, site_fd = -1;
static const char* cred_dir;

/* The PSA driver: the only entropy the library gets, as in KOs */
int mbedtls_platform_get_entropy(psa_driver_get_entropy_flags_t flags, size_t* estimate_bits,
                                 unsigned char* output, size_t output_size) {
    if (!estimate_bits) return PSA_ERROR_INVALID_ARGUMENT;
    *estimate_bits = 0;
    if (flags != PSA_DRIVER_GET_ENTROPY_FLAGS_NONE) return PSA_ERROR_NOT_SUPPORTED;
    if (getenv("WS_TLS_NO_ENTROPY")) return PSA_ERROR_INSUFFICIENT_ENTROPY;
    const int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return PSA_ERROR_INSUFFICIENT_ENTROPY;
    const ssize_t n = read(fd, output, output_size);
    close(fd);
    if (n != (ssize_t)output_size) return PSA_ERROR_INSUFFICIENT_ENTROPY;
    *estimate_bits = output_size * 8u;
    return PSA_SUCCESS;
}

static int32_t n_listen(void* ctx, uint32_t addr, uint16_t port, uint32_t backlog, ws_handle* out) {
    (void)ctx;
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    if (fd < 0) return WS_E_ADAPTER;
    const int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in sa = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(addr) };
    if (bind(fd, (struct sockaddr*)&sa, sizeof sa) || listen(fd, (int)backlog)) { close(fd); return WS_E_IN_USE; }
    ++sockets_open;
    *out = fd;
    return WS_OK;
}
static int32_t n_accept(void* ctx, ws_handle l, ws_handle* out, uint32_t* a, uint16_t* p) {
    (void)ctx; (void)a; (void)p;
    const int fd = accept4(l, 0, 0, SOCK_NONBLOCK);
    if (fd < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? WS_E_AGAIN : WS_E_IO;
    /* small, as KOs's (two segments): a client that stops reading stalls
     * the sender soon instead of the host buffering the whole response */
    const int small = 8192;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
    ++sockets_open;
    *out = fd;
    return WS_OK;
}
static int32_t n_recv(void* ctx, ws_handle h, void* buf, uint32_t cap, uint32_t* got) {
    (void)ctx;
    *got = 0;
    const ssize_t n = recv(h, buf, cap, 0);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? WS_E_AGAIN : WS_E_IO;
    *got = (uint32_t)n;
    return WS_OK;
}
static int32_t n_send(void* ctx, ws_handle h, const void* buf, uint32_t len, uint32_t* sent) {
    (void)ctx;
    *sent = 0;
    const ssize_t n = send(h, buf, len, MSG_NOSIGNAL);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK ? WS_E_AGAIN : WS_E_IO;
    *sent = (uint32_t)n;
    return WS_OK;
}
static int32_t n_close(void* ctx, ws_handle h) {
    (void)ctx;
    --sockets_open;
    return close(h) ? WS_E_IO : WS_OK;
}

/* The site: config root /srv/www is SITE_DIR; names below it only */
static int32_t f_open_root(void* ctx, const char* path, uint32_t n, ws_handle* out) {
    (void)ctx; (void)path; (void)n;
    *out = 1;
    return WS_OK;
}
static int32_t f_open(void* ctx, ws_handle root, const char* rel, uint32_t n, ws_handle* out) {
    (void)ctx;
    char name[256];
    if (root != 1 || n >= sizeof name) return WS_E_INVALID;
    memcpy(name, rel, n);
    name[n] = 0;
    const int fd = openat(site_fd, name, O_RDONLY);
    if (fd < 0) return WS_E_NOT_FOUND;
    ++files_open;
    *out = fd;
    return WS_OK;
}
static int32_t f_size(void* ctx, ws_handle h, uint64_t* out) {
    (void)ctx;
    struct stat st;
    if (fstat(h, &st)) return WS_E_IO;
    *out = (uint64_t)st.st_size;
    return WS_OK;
}
static int32_t f_read(void* ctx, ws_handle h, uint64_t off, void* buf, uint32_t cap, uint32_t* got) {
    (void)ctx;
    const ssize_t n = pread(h, buf, cap, (off_t)off);
    if (n < 0) return WS_E_IO;
    *got = (uint32_t)n;
    return WS_OK;
}
static int32_t f_close(void* ctx, ws_handle h) {
    (void)ctx;
    if (h == 1) return WS_OK;
    --files_open;
    return close(h) ? WS_E_IO : WS_OK;
}
static uint64_t c_mono(void* ctx) {
    (void)ctx;
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}
static int32_t c_utc(void* ctx, int64_t* out) { (void)ctx; *out = (int64_t)time(0); return WS_OK; }
static int32_t e_fill(void* ctx, void* b, uint32_t n) {
    size_t bits;
    (void)ctx;
    return mbedtls_platform_get_entropy(PSA_DRIVER_GET_ENTROPY_FLAGS_NONE, &bits, b, n) ? WS_E_ADAPTER : WS_OK;
}
static int stop_req(void* ctx) { (void)ctx; return stop_flag; }

static int read_file(const char* name, const char* ext, uint8_t* buf, uint32_t cap, uint32_t* len) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.%s", cred_dir, name, ext);
    FILE* f = fopen(path, "rb");
    if (!f) return WS_E_NOT_FOUND;
    const size_t n = fread(buf, 1, cap, f);
    const int more = fgetc(f) != EOF;
    fclose(f);
    if (more) return WS_E_TOO_LONG;
    *len = (uint32_t)n;
    return WS_OK;
}
static int32_t load(void* ctx, const char* name, uint8_t* cert, uint32_t cert_cap, uint32_t* cert_len,
                    uint8_t* key, uint32_t key_cap, uint32_t* key_len) {
    (void)ctx;
    int32_t r = read_file(name, "crt", cert, cert_cap, cert_len);
    if (r == WS_OK) r = read_file(name, "key", key, key_cap, key_len);
    return r;
}

static void on_done(void* ctx, const ws_conn_result* r) {
    (void)ctx;
    printf("DONE %u %u %u %d %u %llu\n", r->number, r->end, r->status, (int)r->result, r->secure,
           (unsigned long long)r->body);
    fflush(stdout);
}

static void on_signal(int s) { (void)s; stop_flag = 1; }
static volatile sig_atomic_t reload_flag;
static void on_reload(int s) { (void)s; reload_flag = 1; }

/* The certificates' clock: WS_TLS_UNTRUSTED (no trusted time: dates not
 * checked), WS_TLS_NOW=SECONDS (a fixed time), else the host's */
static int32_t h_utc(void* ctx, int64_t* out) {
    (void)ctx;
    if (getenv("WS_TLS_UNTRUSTED")) return WS_E_ADAPTER;
    const char* now = getenv("WS_TLS_NOW");
    *out = now ? (int64_t)strtoll(now, 0, 10) : (int64_t)time(0);
    return WS_OK;
}
static void print_info(const char* what) {
    const ws_kos_tls_info* i = ws_kos_tls_last_info();
    printf("%s names=%s until=%s trusted=%u\n", what, i->names, i->not_after_date, i->time_trusted);
    fflush(stdout);
}

static ws_engine engine;
static ws_static_state static_state;
static ws_server server;
static uint8_t arena[WS_MEMORY_BUDGET];

int main(int argc, char** argv) {
    if (argc < 5) { fprintf(stderr, "usage: %s PORT SITE_DIR CRED_DIR NAME [STOP_AFTER]\n", argv[0]); return 2; }
    const unsigned port = (unsigned)atoi(argv[1]);
    site_fd = open(argv[2], O_RDONLY | O_DIRECTORY);
    cred_dir = argv[3];
    const uint32_t stop_after = argc > 5 ? (uint32_t)atoi(argv[5]) : 0;
    if (site_fd < 0) return 2;
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGUSR1, on_reload);
    static const ws_net_ops net = { n_listen, n_accept, n_recv, n_send, n_close };
    static const ws_fs_ops fs = { f_open_root, f_open, f_size, f_read, f_close };
    static const ws_clock_ops clock_ops = { c_mono, c_utc };
    static const ws_entropy_ops entropy = { e_fill };
    const ws_kos_tls_source source = { load, h_utc, 0 };
    ws_kos_tls_setup(&net, 0, &source);
    const ws_platform p = { WS_PLATFORM_ABI, 0, &net, &fs, &clock_ops, &entropy, &ws_kos_tls_ops, 0,
                            stop_req, arena, sizeof arena };
    ws_handler h;
    ws_static_handler(&h, &static_state);
    char text[512];
    snprintf(text, sizeof text,
             "format = kos-webserver 1\nroot = /srv/www\nlisten = 127.0.0.1\nhttp = off\n"
             "https = on\nhttps_port = %u\ncertificate = %s\nmax_connections = 3\n"
             "header_timeout_ms = 2000\nsend_timeout_ms = 3000\n", port, argv[4]);
    ws_diag d;
    int32_t r = ws_engine_init(&engine, &p);
    if (r == WS_OK) r = ws_engine_register_handler(&engine, &h);
    if (r == WS_OK) r = ws_engine_load_text(&engine, text, strlen(text), &d);
    if (r == WS_OK) r = ws_engine_start(&engine);
    if (r != WS_OK) {
        printf("REFUSED %s %s (%d); listening %d\n", ws_result_name(r), ws_kos_tls_reason_text(ws_kos_tls_reason()),
               (int)ws_kos_tls_library_error(), sockets_open);
        return 2;
    }
    r = ws_server_start(&server, &engine, on_done, 0);
    if (r != WS_OK) { printf("REFUSED server %s\n", ws_result_name(r)); return 2; }
    print_info("INFO");
    printf("READY %u\n", port);
    fflush(stdout);
    server.accept_limit = stop_after;
    while (ws_server_running(&server)) {
        if (stop_after && server.stats.accepted >= stop_after && !server.stats.open) break;
        /* the credentials were replaced (#620): new connections get the new ones */
        if (reload_flag) {
            reload_flag = 0;
            const int32_t rr = ws_engine_reload_credentials(&engine);
            if (rr == WS_OK) print_info("RELOAD OK");
            else {
                printf("RELOAD REFUSED %s; credentials=%u\n", ws_kos_tls_reason_text(ws_kos_tls_reason()),
                       ws_kos_tls_credentials_open());
                fflush(stdout);
            }
        }
        if (!ws_server_poll(&server)) usleep(1000);
    }
    const ws_server_stats st = server.stats;
    ws_server_stop(&server);
    printf("SUMMARY accepted=%u responses=%u ok=%u handshakes=%u refused=%u timeouts=%u gone=%u "
           "sessions=%u credentials=%u sockets=%d files=%d\n",
           st.accepted, st.responses, st.status_2xx, st.tls_handshakes, st.tls_refused, st.timeouts, st.gone,
           ws_kos_tls_sessions_open(), ws_kos_tls_credentials_open(), sockets_open, files_open);
    return 0;
}
