/* ipinfo's RDAP client (ipinfo_rdap.h). The transport is the TCP broker of
   kos/user_tcp.h: the kernel lets this process reach only the servers its
   launcher chose, port 443. TLS is KOs's adapter of #166 (web_tls.c) over
   the bundled Mbed TLS, with Mozilla's roots and their restrictions (KCA2) checked against the
   digest pinned here. */
#include "web_tls.h"
#include <mbedtls/memory_buffer_alloc.h>
#include <mbedtls/platform.h>
#include <psa/crypto.h>
#include <string.h>
/* The compiler's stdint.h already defined these types (web_tls_probe.c) */
#define LIBC__STDINT_H
#include <kos/user_tcp.h>
#include <kos/user_system.h>
#include "ipinfo_rdap.h"
#include "web_runtime.h"
#include "web_utc.h"

extern const unsigned char kos_ipinfo_roots[], kos_ipinfo_roots_end[];

/* tools/mozilla_roots.py BUNDLE_SHA256: the KCA2 of NSS's certdata.txt */
static const unsigned char roots_sha256[32] = {
    0xb5, 0x59, 0xe0, 0x73, 0xab, 0xad, 0x68, 0xf9, 0xe7, 0x79, 0x15, 0xd0, 0xd9, 0x3a, 0x3c, 0x04,
    0x2b, 0xaa, 0xb1, 0x07, 0x9e, 0x2b, 0xb5, 0xa5, 0x38, 0x62, 0xba, 0xb6, 0x4b, 0x64, 0xf7, 0xe9,
};

#define ANSWER_MAX (96u * 1024u)  /* one HTTP response, headers included */
#define TLS_TIMEOUT_US 20000000u  /* the handshake, the request and the answer */
#define RTC_SLACK (24u * 3600u)   /* the RTC may keep local time, and drift */
#define CERT_TIMEOUT_US 15000000u /* the certificate's handshake */

static unsigned char heap[512 * 1024] __attribute__((aligned(16)));
static unsigned char answer[ANSWER_MAX + 1];
static kos_tls_client client;
static int started;
static int rtc_used;

typedef struct { uint32_t handle; unsigned pending, requested, broken; } peer;   /* broken: TCP failed */

static int32_t sys(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static void pause_one(void) { (void)sys(KOS_SC_SLEEP_TICKS, 1, 0, 0); }
static void platform_exit(int code) {
    (void)sys(KOS_SC_EXIT, (uint32_t)code, 0, 0);
    for (;;) pause_one();
}

static int mono(void *ctx, uint64_t *out) { (void)ctx; return kos_web_now_us(out); }

/* The certificates' time: KOs's trusted UTC (#160) when the boot set one up;
   else the RTC widened by a day each way, and the answer is marked */
static int utc(void *ctx, uint64_t *lo, uint64_t *hi) {
    (void)ctx;
    kos_web_utc_window w;
    if (kos_web_utc_for_certificates(&w) == KOS_UTC_TRUSTED) {
        *lo = w.earliest;
        *hi = w.latest;
        return 0;
    }
    kos_user_rtc_info_t t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    if (sys(KOS_SC_RTC_INFO, (uint32_t)(uintptr_t)&t, sizeof t, 0) != KOS_SC_OK) return -1;
    if (t.year < 2026) return -1;                 /* before this release: not plausible */
    const uint64_t now = rdap_unix_seconds(t.year, t.month, t.day, t.hour, t.minute, t.second);
    if (!now) return -1;
    rtc_used = 1;
    *lo = now - RTC_SLACK;
    *hi = now + RTC_SLACK;
    return 0;
}
static int never(void *ctx) { (void)ctx; return 0; }

/* Mbed TLS's nonblocking BIO over the broker (as web_tls_probe.c) */
static int pending_result(peer *p, unsigned kind, unsigned length, kos_user_tcp_result_t *r) {
    if (p->pending != kind || length < p->requested) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    const int32_t e = kos_tcp_poll(p->handle, r);
    if (e == KOS_SC_E_AGAIN) return kind == 1 ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_WANT_READ;
    if (e) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    p->pending = 0;
    return 0;
}
static int tx(void *ctx, const unsigned char *buf, size_t len) {
    peer *p = ctx;
    const unsigned n = len > KOS_USER_TCP_MAX_BYTES ? KOS_USER_TCP_MAX_BYTES : (unsigned)len;
    if (!p->pending) {
        const int32_t e = kos_tcp_write(p->handle, buf, n);
        if (e == KOS_SC_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (e) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        p->pending = 1;
        p->requested = n;
    }
    kos_user_tcp_result_t r;
    const int e = pending_result(p, 1, n, &r);
    if (e) return e;
    if (r.result == KOS_SC_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (r.result > 0 && !r.count && (unsigned)r.result <= p->requested) return r.result;
    p->broken = 1;
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int rx(void *ctx, unsigned char *buf, size_t len) {
    peer *p = ctx;
    const unsigned n = len > KOS_USER_TCP_MAX_BYTES ? KOS_USER_TCP_MAX_BYTES : (unsigned)len;
    if (!p->pending) {
        const int32_t e = kos_tcp_read(p->handle, 100, n);
        if (e == KOS_SC_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_READ;
        if (e) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        p->pending = 2;
        p->requested = n;
    }
    kos_user_tcp_result_t r;
    const int e = pending_result(p, 2, n, &r);
    if (e) return e;
    if (r.result == KOS_SC_E_AGAIN || r.result == KOS_SC_E_TIMEOUT) return MBEDTLS_ERR_SSL_WANT_READ;
    if (r.result < 0 || r.count != (uint32_t)r.result || r.count > p->requested) {
        p->broken = 1;                            /* reset, or the network failed */
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    memcpy(buf, r.bytes, r.count);
    return r.result;                              /* 0: the server closed */
}

static int waiting(int e) { return e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE; }

/* The connection's result, polled for at most 6 s */
static int32_t connected(uint32_t h) {
    uint64_t start = 0, now = 0;
    kos_user_tcp_result_t r;
    if (kos_web_now_us(&start)) return KOS_SC_E_IO;
    for (;;) {
        const int32_t e = kos_tcp_poll(h, &r);
        if (e != KOS_SC_E_AGAIN) return e ? e : r.result;
        if (kos_web_now_us(&now) || now < start || now - start > 6000000u) return KOS_SC_E_TIMEOUT;
        pause_one();
    }
}

static const char *find(const char *s, size_t len, const char *what) {
    const size_t n = strlen(what);
    for (size_t i = 0; i + n <= len; ++i)
        if (!memcmp(s + i, what, n)) return s + i;
    return 0;
}

/* True when the response is whole: Content-Length bytes after the headers,
   or a chunked body's last chunk. A server that closes ends it anyway. */
static int whole(const char *s, size_t len) {
    const char *end = find(s, len, "\r\n\r\n");
    if (!end) return 0;
    const size_t head = (size_t)(end - s) + 4;
    for (const char *line = s; line < end;) {
        const char *eol = find(line, (size_t)(end - line) + 2, "\r\n");
        if (!eol) break;
        const size_t n = (size_t)(eol - line);
        if (n > 15) {
            char key[16];
            for (int i = 0; i < 15; ++i) key[i] = (char)(line[i] >= 'A' && line[i] <= 'Z' ? line[i] + 32 : line[i]);
            key[15] = 0;
            if (!memcmp(key, "content-length:", 15)) {
                size_t want = 0;
                for (const char *v = line + 15; v < eol; ++v)
                    if (*v >= '0' && *v <= '9') want = want * 10 + (size_t)(*v - '0');
                return len - head >= want;
            }
        }
        line = eol + 2;
    }
    return len - head >= 5 && !memcmp(s + len - 5, "0\r\n\r\n", 5);
}

static const char *tls_error(int e) {
    switch (e) {
    case MBEDTLS_ERR_X509_CERT_VERIFY_FAILED: return "the server's certificate did not verify";
    case MBEDTLS_ERR_SSL_TIMEOUT: return "no answer in time";
    case MBEDTLS_ERR_SSL_BAD_INPUT_DATA: return "the server's name is not usable for TLS";
    case MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE: return "TLS 1.3 handshake refused";
    default: return "TLS failed";
    }
}

/* Port 443 of `address`, connected: the handle, or 0 with *error set */
static int32_t open_stream(uint32_t address, const char **error) {
    /* One stream per process: the previous query's slot frees asynchronously */
    int32_t h = KOS_SC_E_CAPACITY;
    for (unsigned tries = 0; tries < 300 && (h == KOS_SC_E_CAPACITY || h == KOS_SC_E_AGAIN); ++tries) {
        h = kos_tcp_connect_ipv4(address, 443, 5000);
        if (h == KOS_SC_E_CAPACITY || h == KOS_SC_E_AGAIN) pause_one();
    }
    if (h <= 0) {
        *error = h == KOS_SC_E_ACCESS ? "not allowed to reach that server"
               : h == KOS_SC_E_CAPACITY ? "busy: another connection is still open"
               : "TCP unavailable (no route or no interface)";
        return 0;
    }
    const int32_t c = connected((uint32_t)h);
    if (c) {
        kos_tcp_cancel((uint32_t)h);
        *error = c == KOS_SC_E_CONNREFUSED ? "connection refused (nothing listens on port 443)"
               : c == KOS_SC_E_TIMEOUT ? "no answer in time" : "connection failed";
        return 0;
    }
    return h;
}

const char *ipinfo_rdap_start(void) {
    if (started) return 0;
    mbedtls_platform_set_exit(platform_exit);
    mbedtls_memory_buffer_alloc_init(heap, sizeof heap);
    if (psa_crypto_init() != PSA_SUCCESS) {
        mbedtls_memory_buffer_alloc_free();
        return "no trusted entropy source for TLS; boot with entropy=rdseed (or entropy=rdseed-vm)";
    }
    started = 1;
    return 0;
}

void ipinfo_rdap_stop(void) {
    if (!started) return;
    mbedtls_psa_crypto_free();
    mbedtls_memory_buffer_alloc_free();
    started = 0;
}

void ipinfo_rdap_ask(const kos_ipinfo_rdap_t *q, ipinfo_rdap_answer *out) {
    memset(out, 0, sizeof *out);
    if (!started) { out->error = "TLS is not set up"; return; }
    if (!q->server) { out->error = q->host[0] ? "the server's name did not resolve" : "no RDAP server"; return; }
    uint64_t lo, hi;
    rtc_used = 0;
    if (utc(0, &lo, &hi)) {
        out->error = "no usable clock to check certificates (neither trusted UTC nor a plausible RTC)";
        return;
    }
    char request[400];
    const size_t request_len = rdap_http_request(request, sizeof request, q->host, q->path);
    if (!request_len) { out->error = "the query does not fit"; return; }

    const int32_t h = open_stream(q->server, &out->error);
    if (!h) return;
    peer p = {(uint32_t)h, 0, 0, 0};
    const kos_tls_io io = {&p, tx, rx, mono, utc, never};
    int e = kos_tls_begin_bundle(&client, &io, q->host, kos_ipinfo_roots,
                                 (size_t)(kos_ipinfo_roots_end - kos_ipinfo_roots), roots_sha256, TLS_TIMEOUT_US);
    if (!e)
        do {
            e = kos_tls_step(&client);
            if (waiting(e)) pause_one();
        } while (waiting(e));
    size_t sent = 0, got = 0;
    while (!e && sent < request_len) {
        e = kos_tls_write(&client, (const unsigned char *)request + sent, request_len - sent);
        if (waiting(e)) { pause_one(); e = 0; continue; }
        if (e > 0) { sent += (size_t)e; e = 0; }
    }
    int too_large = 0;
    while (!e) {
        if (got == ANSWER_MAX) { too_large = 1; break; }
        e = kos_tls_read(&client, answer + got, ANSWER_MAX - got);
        if (waiting(e)) { pause_one(); e = 0; continue; }
        if (e > 0) {
            got += (size_t)e;
            e = 0;
            if (whole((const char *)answer, got)) break;
        }
    }
    /* The server's close ends the answer as well */
    if (e == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || e == MBEDTLS_ERR_SSL_CONN_EOF) e = got ? 0 : e;
    out->unverified_time = rtc_used;
    kos_tls_free(&client);
    kos_tcp_cancel((uint32_t)h);
    if (too_large) { out->error = "the answer is larger than 96 KiB"; return; }
    if (e) { out->error = p.broken ? "the connection was reset (by the server or the network)" : tls_error(e); return; }

    unsigned status = 0;
    char *body = 0, location[96];
    size_t body_len = 0;
    if (rdap_http_response((char *)answer, got, &status, &body, &body_len, location, sizeof location)) {
        out->error = "not an HTTP answer";
        return;
    }
    if (status == 404) { out->ok = 1; out->result.not_found = 1; return; }
    if (status >= 300 && status < 400) { out->error = "the server redirected elsewhere"; return; }
    if (status == 429) { out->error = "the server asks to wait (rate limit)"; return; }
    if (status != 200) { out->error = "the server answered an HTTP error"; return; }
    const int parsed = rdap_parse(body, body_len, &out->result);
    if (parsed == RDAP_E_LIMIT) { out->error = "the answer is too complex"; return; }
    if (parsed) { out->error = "not an RDAP answer"; return; }
    out->ok = 1;
}

/* ---------------------------------------------------------------- the host's certificate (#445) */

static void copy_text(char *out, size_t size, const char *s) {
    size_t n = 0;
    for (; s[n] && n + 1 < size; ++n) out[n] = s[n];
    out[n] = 0;
}

void ipinfo_cert_inspect(uint32_t address, const char *identity, ipinfo_cert_answer *out) {
    memset(out, 0, sizeof *out);
    cert_report_init(&out->report);
    if (!started) { out->error = "TLS is not set up"; return; }
    uint64_t lo = 0, hi = 0;
    rtc_used = 0;
    if (!utc(0, &lo, &hi)) out->now = lo + (hi - lo) / 2;
    const int32_t h = open_stream(address, &out->error);
    if (!h) return;
    peer p = {(uint32_t)h, 0, 0, 0};
    const kos_tls_io io = {&p, tx, rx, mono, utc, never};
    int e = kos_tls_begin_inspect(&client, &io, identity, kos_ipinfo_roots,
                                  (size_t)(kos_ipinfo_roots_end - kos_ipinfo_roots), roots_sha256,
                                  CERT_TIMEOUT_US, cert_report_add, &out->report);
    if (!e)
        do {
            e = kos_tls_step(&client);
            if (waiting(e)) pause_one();
        } while (waiting(e));
    out->no_time = client.no_time;
    out->unverified_time = rtc_used && !client.no_time;
    if (!e) {
        out->ok = 1;
        out->flags = kos_tls_verify_flags(&client);
        const mbedtls_x509_time *distrust = kos_tls_distrust_after(&client);
        if (distrust) cert_time_text(distrust, out->distrust_after);
        const char *v = mbedtls_ssl_get_version(&client.ssl);
        const char *s = mbedtls_ssl_get_ciphersuite(&client.ssl);
        copy_text(out->version, sizeof out->version, v ? v : "?");
        copy_text(out->suite, sizeof out->suite, s ? s : "?");
    } else {
        out->error = p.broken ? "the connection was reset during the handshake (by the host or the network)"
                   : e == MBEDTLS_ERR_SSL_TIMEOUT ? "no TLS answer in time"
                   : e == MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION || e == MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE
                       ? "the host does not offer TLS 1.3 (KOs speaks only TLS 1.3)"
                   : e == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE
                       ? "the host refused the handshake: most likely it does not offer TLS 1.3"
                   : e == MBEDTLS_ERR_SSL_BAD_INPUT_DATA ? "the name is not usable for TLS"
                   : 0;
        if (!out->error) {
            static const char digits[] = "0123456789abcdef";
            unsigned v = (unsigned)-e;
            char *p = out->failure + sizeof "the TLS handshake failed (-0x" - 1;
            copy_text(out->failure, sizeof out->failure, "the TLS handshake failed (-0x0000)");
            for (int i = 3; i >= 0; --i) { p[i] = digits[v & 15]; v >>= 4; }
            out->error = out->failure;
        }
    }
    /* Handshake only: nothing is sent after it, the stream is dropped */
    kos_tls_free(&client);
    kos_tcp_cancel((uint32_t)h);
}
