/* KOs Browser's network (browser_net.h). Compiled as Mbed TLS is (the
   flags of tools/kos_tls_lib.py), linked with the bundled library and
   Mozilla's root store. */
#include "web_tls.h"
#include <mbedtls/memory_buffer_alloc.h>
#include <mbedtls/platform.h>
#include <psa/crypto.h>
#include <string.h>
/* The compiler's stdint.h already defined these types (web_tls_probe.c) */
#define LIBC__STDINT_H
#include <kos/user_tcp.h>
#include <kos/user_dns.h>
#include <kos/user_system.h>
#include "browser_net.h"
#include "web_http.h"
#include "web_roots.h"
#include "web_utc.h"

extern const unsigned char kos_browser_roots[], kos_browser_roots_end[];

#define DNS_TIMEOUT_MS 5000u
#define CONNECT_TIMEOUT_US 8000000u   /* the broker's slot, then the handshake of TCP */
#define TLS_TIMEOUT_US 30000000u      /* the session: handshake, request and answer */
#define HTTP_TIMEOUT_US 30000000u
#define RTC_SLACK (24u * 3600u)       /* the RTC may keep local time, and drift */

enum { S_IDLE, S_DNS, S_OPEN, S_CONNECTING, S_TLS, S_HTTP, S_DONE, S_FAILED };

static unsigned char heap[512 * 1024] __attribute__((aligned(16)));
static unsigned char body[WEB_HTTP_BODY_MAX];
static kos_tls_client tls;
static web_http_client http;
static struct browser_net_page page;
static struct web_url target;
static char url_text[WEB_URL_INPUT_MAX + 1];
static int psa_ready;       /* 1 set up, -1 refused: no trusted entropy */
static int rtc_used;

static struct {
    int state;
    uint32_t dns, stream, address;
    unsigned pending, requested, broken;   /* the broker's one operation in flight */
    uint64_t started;
    int tls_open;
} f;

static int32_t sys(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static void platform_exit(int code) {
    (void)sys(KOS_SC_EXIT, (uint32_t)code, 0, 0);
    for (;;) (void)sys(KOS_SC_SLEEP_TICKS, 1, 0, 0);
}
static int now_us(uint64_t *out) {
    uint64_t v = 0;
    if (sys(KOS_SC_UPTIME, (uint32_t)(uintptr_t)&v, sizeof v, 0) < 0) return -1;
    *out = v;
    return 0;
}
static int mono(void *ctx, uint64_t *out) { (void)ctx; return now_us(out); }
static int never(void *ctx) { (void)ctx; return 0; }

static uint64_t unix_seconds(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                             unsigned second) {
    if (year < 1970 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 ||
        minute > 59 || second > 60)
        return 0;
    const unsigned y = year - (month <= 2);   /* days from civil (H. Hinnant) */
    const unsigned era = y / 400, yoe = y - era * 400;
    const unsigned doy = (153 * (month + (month > 2 ? (unsigned)-3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return ((uint64_t)era * 146097 + doe - 719468) * 86400 + hour * 3600u + minute * 60u + second;
}
/* The time a page's scripts see (#162): the middle of the trusted UTC window,
   else the RTC as it is, else 0 */
uint64_t browser_utc_ms(void) {
    kos_web_utc_window w;
    if (kos_web_utc_for_certificates(&w) == KOS_UTC_TRUSTED) return (w.earliest + (w.latest - w.earliest) / 2u) * 1000u;
    kos_user_rtc_info_t t;
    memset(&t, 0, sizeof t);
    t.size = sizeof t;
    if (sys(KOS_SC_RTC_INFO, (uint32_t)(uintptr_t)&t, sizeof t, 0) != KOS_SC_OK || t.year < 2026) return 0;
    return unix_seconds(t.year, t.month, t.day, t.hour, t.minute, t.second) * 1000u;
}

/* The certificates' time, as ipinfo: KOs's trusted UTC (#160) when the boot
   set one up; else the RTC widened by a day each way, and the page is marked */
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
    const uint64_t now = unix_seconds(t.year, t.month, t.day, t.hour, t.minute, t.second);
    if (!now) return -1;
    rtc_used = 1;
    *lo = now - RTC_SLACK;
    *hi = now + RTC_SLACK;
    return 0;
}

/* ------------------------------------------------ the broker, as Mbed TLS's nonblocking BIO */

static int pending_result(unsigned kind, unsigned length, kos_user_tcp_result_t *r) {
    if (f.pending != kind || length < f.requested) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    const int32_t e = kos_tcp_poll(f.stream, r);
    if (e == KOS_SC_E_AGAIN) return kind == 1 ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_WANT_READ;
    if (e) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    f.pending = 0;
    return 0;
}
static int tx(void *ctx, const unsigned char *buf, size_t len) {
    (void)ctx;
    const unsigned n = len > KOS_USER_TCP_MAX_BYTES ? KOS_USER_TCP_MAX_BYTES : (unsigned)len;
    if (!f.pending) {
        const int32_t e = kos_tcp_write(f.stream, buf, n);
        if (e == KOS_SC_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_WRITE;
        if (e) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        f.pending = 1;
        f.requested = n;
    }
    kos_user_tcp_result_t r;
    const int e = pending_result(1, n, &r);
    if (e) return e;
    if (r.result == KOS_SC_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (r.result > 0 && !r.count && (unsigned)r.result <= f.requested) return r.result;
    f.broken = 1;
    return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int rx(void *ctx, unsigned char *buf, size_t len) {
    (void)ctx;
    const unsigned n = len > KOS_USER_TCP_MAX_BYTES ? KOS_USER_TCP_MAX_BYTES : (unsigned)len;
    if (!f.pending) {
        const int32_t e = kos_tcp_read(f.stream, 100, n);
        if (e == KOS_SC_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_READ;
        if (e) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        f.pending = 2;
        f.requested = n;
    }
    kos_user_tcp_result_t r;
    const int e = pending_result(2, n, &r);
    if (e) return e;
    if (r.result == KOS_SC_E_AGAIN || r.result == KOS_SC_E_TIMEOUT) return MBEDTLS_ERR_SSL_WANT_READ;
    if (r.result < 0 || r.count != (uint32_t)r.result || r.count > f.requested) {
        f.broken = 1;                             /* reset, or the network failed */
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    memcpy(buf, r.bytes, r.count);
    return r.result;                              /* 0: the server closed */
}
static int waiting(int e) { return e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE; }

/* HTTP's transport: the TCP stream itself (http://) or the TLS session */
static int plain_send(void *ctx, const unsigned char *b, size_t n) {
    const int e = tx(ctx, b, n);
    return waiting(e) ? WEB_HTTP_IO_WAIT : e < 0 ? -2 : e;
}
static int plain_recv(void *ctx, unsigned char *b, size_t n) {
    const int e = rx(ctx, b, n);
    return waiting(e) ? WEB_HTTP_IO_WAIT : e < 0 ? -2 : e;
}
static int tls_send(void *ctx, const unsigned char *b, size_t n) {
    (void)ctx;
    const int e = kos_tls_write(&tls, b, n);
    return waiting(e) ? WEB_HTTP_IO_WAIT : e <= 0 ? -2 : e;
}
static int tls_recv(void *ctx, unsigned char *b, size_t n) {
    (void)ctx;
    const int e = kos_tls_read(&tls, b, n);
    if (waiting(e)) return WEB_HTTP_IO_WAIT;
    if (e == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;   /* an authenticated end */
    return e < 0 ? -2 : e;                                  /* a bare TCP close is not */
}

/* ------------------------------------------------------------------------- the fetch */

size_t browser_url_text(const struct web_url *u, char *out, size_t cap) {
    if (!u || !out || !cap || (u->scheme != WEB_URL_HTTP && u->scheme != WEB_URL_HTTPS)) return 0;
    size_t n = 0;
    const int https = u->scheme == WEB_URL_HTTPS;
#define PUT(s) do { const char *s_ = (s); const size_t l_ = strlen(s_); \
                    if (l_ >= cap - n) return 0; \
                    memcpy(out + n, s_, l_); n += l_; } while (0)
    PUT(https ? "https://" : "http://");
    PUT(u->host);
    if (u->port != (https ? 443u : 80u)) {
        char digits[8];
        size_t p = sizeof digits - 1;
        unsigned v = u->port;
        digits[p] = 0;
        do { digits[--p] = (char)('0' + v % 10u); v /= 10u; } while (v);
        PUT(":");
        PUT(digits + p);
    }
    PUT(u->path[0] ? u->path : "/");
    if (u->has_query) { PUT("?"); PUT(u->query); }
#undef PUT
    out[n] = 0;
    return n;
}

static int ipv4_literal(const char *s, uint32_t *out) {
    uint32_t a = 0;
    for (int part = 0; part < 4; ++part) {
        unsigned v = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10 + (unsigned)(*s++ - '0'); ++digits; }
        if (!digits || v > 255) return 0;
        a = a << 8 | v;
        if (part < 3 && *s++ != '.') return 0;
    }
    if (*s) return 0;
    *out = a;
    return 1;
}

static void release(void) {
    if (f.tls_open) { kos_tls_free(&tls); f.tls_open = 0; }
    if (f.dns) { (void)kos_user_dns_cancel(f.dns); f.dns = 0; }
    if (f.stream) { (void)kos_tcp_cancel(f.stream); f.stream = 0; }
    f.pending = 0;
}
static int failed(const char *why) {
    release();
    f.state = S_FAILED;
    page.error = why;
    page.body = 0;
    page.length = 0;
    return BROWSER_NET_FAILED;
}

void browser_net_cancel(void) {
    if (f.state == S_IDLE || f.state == S_DONE || f.state == S_FAILED) return;
    release();
    f.state = S_IDLE;
}
const struct browser_net_page *browser_net_page(void) { return &page; }

static const char *setup_tls(void) {
    if (psa_ready > 0) return 0;
    if (psa_ready < 0) return "HTTPS unavailable: no trusted entropy source (boot with entropy=rdseed)";
    mbedtls_platform_set_exit(platform_exit);
    mbedtls_memory_buffer_alloc_init(heap, sizeof heap);
    if (psa_crypto_init() != PSA_SUCCESS) {
        mbedtls_memory_buffer_alloc_free();
        psa_ready = -1;
        return "HTTPS unavailable: no trusted entropy source (boot with entropy=rdseed)";
    }
    psa_ready = 1;
    return 0;
}

int browser_net_begin(const struct web_url *url) {
    browser_net_cancel();
    memset(&page, 0, sizeof page);
    memset(&f, 0, sizeof f);
    page.phase = "Resolving";
    if (!url || !browser_url_text(url, url_text, sizeof url_text)) return failed("Unsupported address");
    target = *url;
    if (target.scheme == WEB_URL_HTTPS) {
        const char *e = setup_tls();
        if (e) return failed(e);
    }
    if (now_us(&f.started)) return failed("No clock");
    if (ipv4_literal(target.host, &f.address)) {
        f.state = S_OPEN;
        return BROWSER_NET_MORE;
    }
    const int32_t h = kos_user_dns_start(target.host, (uint32_t)strlen(target.host), DNS_TIMEOUT_MS);
    if (h <= 0)
        return failed(h == KOS_SC_E_ACCESS ? "This browser may not use the network (start it from the desktop)"
                    : h == KOS_SC_E_UNAVAILABLE ? "No network: no DNS server configured"
                    : h == KOS_SC_E_CAPACITY ? "Too many name lookups at once"
                    : "The name cannot be looked up");
    f.dns = (uint32_t)h;
    f.state = S_DNS;
    return BROWSER_NET_MORE;
}

static const char *tls_error(int e) {
    switch (e) {
    case MBEDTLS_ERR_X509_CERT_VERIFY_FAILED: {
        const uint32_t flags = kos_tls_verify_flags(&tls);
        if (flags & MBEDTLS_X509_BADCERT_EXPIRED) return "Not secure: the certificate has expired";
        if (flags & MBEDTLS_X509_BADCERT_FUTURE) return "Not secure: the certificate is not valid yet";
        if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) return "Not secure: the certificate is for another name";
        if (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) return "Not secure: the certificate's issuer is not trusted";
        if (flags & KOS_TLS_BADCERT_DISTRUSTED) return "Not secure: Mozilla no longer trusts this issuer";
        if (flags & KOS_TLS_BADCERT_NAME_CONSTRAINT) return "Not secure: the issuer may not certify this name";
        return rtc_used ? "Not secure: the certificate did not verify (the clock is not verified)"
                        : "Not secure: the certificate did not verify";
    }
    case MBEDTLS_ERR_SSL_TIMEOUT: return "The server did not answer in time";
    case MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION:
    case MBEDTLS_ERR_SSL_HANDSHAKE_FAILURE: return "Secure connection refused: the server does not offer TLS 1.3";
    case MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE:     /* badssl's tls-v1-2: a protocol_version alert */
        return "Secure connection refused by the server: most likely it does not offer TLS 1.3";
    case MBEDTLS_ERR_SSL_BAD_INPUT_DATA: return "The name is not usable for a secure connection";
    default: return f.broken ? "The connection was reset" : "Secure connection failed";
    }
}
static const char *http_error(int e) {
    switch (e) {
    case WEB_HTTP_LIMIT:
        return http.in_body ? "The page is larger than 1 MiB"
                            : "The server's answer has more headers than this browser reads";
    case WEB_HTTP_UNSUPPORTED: return "The server answered in a form this browser does not read";
    case WEB_HTTP_TIMEOUT: return "The server did not answer in time";
    case WEB_HTTP_TRUNCATED: return "The answer was cut short";
    case WEB_HTTP_TRANSPORT:
        if (f.tls_open && tls.error && tls.error != MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
            return tls.error == MBEDTLS_ERR_SSL_CONN_EOF ? "The answer was cut short (no TLS close)" : tls_error(tls.error);
        return f.broken ? "The connection was reset" : "The connection failed";
    default: return "Not a valid HTTP answer";
    }
}

static int start_http(void) {
    const web_http_io io = {0, f.tls_open ? tls_send : plain_send, f.tls_open ? tls_recv : plain_recv, mono, never};
    const int e = f.tls_open
        ? web_http_begin_tls(&http, &io, WEB_HTTP_GET, url_text, strlen(url_text), body, sizeof body, HTTP_TIMEOUT_US)
        : web_http_begin(&http, &io, WEB_HTTP_GET, url_text, strlen(url_text), body, sizeof body, HTTP_TIMEOUT_US);
    if (e != WEB_HTTP_MORE) return failed("The request does not fit");
    page.phase = "Waiting for the server";
    f.state = S_HTTP;
    return BROWSER_NET_MORE;
}

/* One unit of work: MORE when it may be repeated now, 2 when it waits */
#define WAIT 2
static int work(void) {
    uint64_t now = 0;
    if (now_us(&now)) return failed("No clock");
    switch (f.state) {
    case S_DNS: {
        kos_user_dns_result_t r;
        const int32_t e = kos_user_dns_take(f.dns, &r);
        if (e == KOS_SC_E_AGAIN) return WAIT;
        f.dns = 0;                               /* a taken result retires the handle */
        if (e || r.status != KOS_SC_OK || !r.ipv4)
            return failed(e || r.status == KOS_SC_E_TIMEOUT ? "The name server did not answer"
                                                            : "The address was not found (no such name)");
        f.address = r.ipv4;
        f.state = S_OPEN;
        f.started = now;
        return BROWSER_NET_MORE;
    }
    case S_OPEN: {
        page.phase = "Connecting";
        const int32_t h = kos_tcp_connect_ipv4(f.address, target.port, 5000);
        if (h == KOS_SC_E_CAPACITY || h == KOS_SC_E_AGAIN) {   /* the last stream is still closing */
            if (now - f.started > CONNECT_TIMEOUT_US) return failed("Busy: the previous connection is still open");
            return WAIT;
        }
        if (h <= 0)
            return failed(h == KOS_SC_E_ACCESS ? "Blocked: the browser reaches only public web servers (ports 80, 443)"
                        : h == KOS_SC_E_UNAVAILABLE ? "No network: no interface or route"
                        : "The connection could not start");
        f.stream = (uint32_t)h;
        f.state = S_CONNECTING;
        return BROWSER_NET_MORE;
    }
    case S_CONNECTING: {
        kos_user_tcp_result_t r;
        const int32_t e = kos_tcp_poll(f.stream, &r);
        if (e == KOS_SC_E_AGAIN) {
            if (now - f.started > CONNECT_TIMEOUT_US) return failed("The server did not answer in time");
            return WAIT;
        }
        if (e || r.result)
            return failed(r.result == KOS_SC_E_CONNREFUSED ? "Connection refused by the server"
                        : r.result == KOS_SC_E_TIMEOUT ? "The server did not answer in time" : "The connection failed");
        if (target.scheme == WEB_URL_HTTP) return start_http();
        page.phase = "Securing the connection (TLS 1.3)";
        rtc_used = 0;
        const kos_tls_io io = {0, tx, rx, mono, utc, never};
        const int t = kos_tls_begin_bundle(&tls, &io, target.host, kos_browser_roots,
                                           (size_t)(kos_browser_roots_end - kos_browser_roots),
                                           kos_web_roots_sha256, TLS_TIMEOUT_US);
        f.tls_open = 1;
        if (t) {
            uint64_t lo, hi;
            return failed(utc(0, &lo, &hi) ? "No usable clock to check certificates (neither trusted UTC nor the RTC)"
                                           : tls_error(t));
        }
        f.state = S_TLS;
        return BROWSER_NET_MORE;
    }
    case S_TLS: {
        const int e = kos_tls_step(&tls);
        if (waiting(e)) return WAIT;
        if (e) {
            uint64_t lo, hi;
            if (e == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && utc(0, &lo, &hi))
                return failed("No usable clock to check certificates (neither trusted UTC nor the RTC)");
            return failed(tls_error(e));
        }
        page.secure = 1;
        page.time_unverified = rtc_used;
        const char *v = mbedtls_ssl_get_version(&tls.ssl), *s = mbedtls_ssl_get_ciphersuite(&tls.ssl);
        size_t n = 0;
        for (const char *p = v ? v : "TLS"; *p && n + 1 < sizeof page.tls; ++p) page.tls[n++] = *p;
        if (n + 1 < sizeof page.tls) page.tls[n++] = ' ';
        for (const char *p = s ? s : ""; *p && n + 1 < sizeof page.tls; ++p) page.tls[n++] = *p;
        page.tls[n] = 0;
        return start_http();
    }
    case S_HTTP: {
        const int e = web_http_step(&http);
        if (http.response.status) page.phase = "Receiving";
        if (e == WEB_HTTP_MORE) return http.used || http.response.status ? BROWSER_NET_MORE : WAIT;
        if (e != WEB_HTTP_DONE) return failed(http_error(e));
        page.status = http.response.status;
        memcpy(page.mime, http.response.mime, sizeof page.mime);
        memcpy(page.charset, http.response.charset, sizeof page.charset);
        memcpy(page.location, http.response.location, sizeof page.location);
        page.body = body;
        page.length = http.response.body_len;
        release();
        f.state = S_DONE;
        page.phase = "Done";
        return BROWSER_NET_DONE;
    }
    case S_DONE: return BROWSER_NET_DONE;
    case S_FAILED: return BROWSER_NET_FAILED;
    default: return failed("Nothing to load");
    }
}

int browser_net_step(unsigned budget_ms) {
    uint64_t start = 0, now = 0;
    if (now_us(&start)) return failed("No clock");
    for (;;) {
        const int r = work();
        if (r == BROWSER_NET_DONE || r == BROWSER_NET_FAILED) return r;
        if (now_us(&now) || now - start >= (uint64_t)budget_ms * 1000u) return BROWSER_NET_MORE;
        if (r == WAIT) (void)sys(KOS_SC_YIELD, 0, 0, 0);   /* the network's turn */
    }
}

int browser_net_redirect(const struct web_url *document, unsigned hops, struct web_url *out) {
    return web_http_redirect(&http, document, 0, hops, out);
}
const struct web_url *browser_net_url(void) { return &target; }
int browser_net_resource_redirect(const struct web_url *document, unsigned hops, struct web_url *out) {
    return web_http_redirect(&http, document, 1, hops, out);
}
