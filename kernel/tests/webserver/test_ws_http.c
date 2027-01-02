/* Host tests for the HTTP/1.1 server parser and responses (#616):
 * kernel/user/webserver/ws_http.c.
 * Build: cc -std=c11 -I kernel/user/webserver this file + every engine source.
 * Optional argument: fuzz seed (default fixed, printed), so a failure is
 * reproducible with the same number. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "ws_http.h"

static int failures, checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { ++checks; long long va_ = (long long)(a), vb_ = (long long)(b); \
    if (va_ != vb_) { printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va_, vb_); ++failures; } } while (0)

static ws_http_limits limits_default(void) {
    ws_http_limits l;
    ws_http_limits_from(NULL, &l);
    return l;
}

typedef struct outcome {
    int32_t result;
    uint32_t used;          /* bytes taken in total */
} outcome;

/* feed in pieces of `step` bytes (0 = all at once) */
static outcome feed_steps(ws_http_parser* p, const ws_http_limits* l, const char* data, size_t n, size_t step) {
    ws_http_begin(p, l, 0);
    outcome o = { WS_E_AGAIN, 0 };
    size_t at = 0;
    if (step == 0) step = n ? n : 1;
    while (at < n && o.result == WS_E_AGAIN) {
        const size_t len = n - at < step ? n - at : step;
        uint32_t used = 0;
        o.result = ws_http_feed(p, data + at, (uint32_t)len, &used);
        o.used += used;
        at += len;
    }
    return o;
}

static outcome feed(ws_http_parser* p, const char* text) {
    const ws_http_limits l = limits_default();
    return feed_steps(p, &l, text, strlen(text), 0);
}

static int32_t result_of(const char* text) {
    static ws_http_parser p;
    return feed(&p, text).result;
}

/* every split in two, and byte by byte, gives the same outcome */
static void check_fragments(const ws_http_limits* l, const char* data, size_t n) {
    static ws_http_parser whole, part;
    const outcome expect = feed_steps(&whole, l, data, n, 0);
    const outcome bytes = feed_steps(&part, l, data, n, 1);
    CHECK_EQ(bytes.result, expect.result);
    CHECK_EQ(bytes.used, expect.used);
    for (size_t cut = 1; cut < n; ++cut) {
        ws_http_begin(&part, l, 0);
        uint32_t u1 = 0, u2 = 0;
        int32_t r = ws_http_feed(&part, data, (uint32_t)cut, &u1);
        if (r == WS_E_AGAIN) r = ws_http_feed(&part, data + cut, (uint32_t)(n - cut), &u2);
        if (r != expect.result || u1 + u2 != expect.used) {
            printf("FAIL fragment at %zu of %zu: %d/%u vs %d/%u\n", cut, n, r, u1 + u2, expect.result, expect.used);
            ++failures;
        }
        ++checks;
    }
}

static void test_get_head(void) {
    static ws_http_parser p;
    const char* get = "GET /index.html HTTP/1.1\r\nHost: localhost:8080\r\nUser-Agent: test\r\nAccept: */*\r\n\r\n";
    outcome o = feed(&p, get);
    CHECK_EQ(o.result, WS_OK);
    CHECK_EQ(o.used, strlen(get));
    CHECK_EQ(p.method, WS_METHOD_GET);
    CHECK_EQ(p.version_minor, 1);
    CHECK_EQ(p.header_count, 3);
    CHECK_EQ(p.line_bytes, strlen("GET /index.html HTTP/1.1"));
    CHECK_EQ(p.header_bytes, strlen(get) - strlen("GET /index.html HTTP/1.1\r\n"));
    CHECK(strcmp(p.host, "localhost:8080") == 0);
    ws_request req;
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.path, "/index.html") == 0);
    CHECK_EQ(req.method, WS_METHOD_GET);
    CHECK_EQ(req.has_query, 0);

    o = feed(&p, "HEAD /css/site.css?v=2&dark HTTP/1.0\r\nhOsT:   example.org  \r\n\r\n");
    CHECK_EQ(o.result, WS_OK);
    CHECK_EQ(p.method, WS_METHOD_HEAD);
    CHECK_EQ(p.version_minor, 0);
    CHECK(strcmp(p.host, "example.org") == 0);
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.path, "/css/site.css") == 0);
    CHECK(strcmp(req.query, "v=2&dark") == 0);
    CHECK_EQ(req.param_count, 2);

    /* other minor versions are HTTP/1.1; IPv6 literal hosts */
    CHECK_EQ(result_of("GET / HTTP/1.9\r\nHost: [::1]:8080\r\n\r\n"), WS_OK);
    /* Content-Length: 0 once, with optional whitespace */
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\n\r\n"), WS_OK);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length:\t000 \r\n\r\n"), WS_OK);
    /* one empty line may precede the request line (RFC 9112 2.2) */
    CHECK_EQ(result_of("\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n"), WS_OK);
    CHECK_EQ(result_of("\r\n\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n"), WS_E_INVALID);
    /* ignored headers */
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nUpgrade: websocket\r\nConnection: Upgrade, keep-alive\r\n"
                       "Expect: 100-continue\r\nX-Empty:\r\nX-Utf8: caf\xc3\xa9\r\n\r\n"), WS_OK);
    /* before the end: no request */
    ws_http_begin(&p, NULL, 0);
    CHECK_EQ(ws_http_request(&p, &req), WS_E_STATE);
    /* secure flag travels */
    ws_http_begin(&p, NULL, 1);
    uint32_t used;
    const char* s = "GET / HTTP/1.1\r\nHost: a\r\n\r\n";
    CHECK_EQ(ws_http_feed(&p, s, (uint32_t)strlen(s), &used), WS_OK);
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK_EQ(req.secure, 1);
}

static void test_pipelining(void) {
    static ws_http_parser p;
    const char* first = "GET /a.html HTTP/1.1\r\nHost: a\r\n\r\n";
    char two[256];
    snprintf(two, sizeof two, "%sGET /b.html HTTP/1.1\r\nHost: a\r\n\r\n", first);
    outcome o = feed(&p, two);
    CHECK_EQ(o.result, WS_OK);
    CHECK_EQ(o.used, strlen(first));            /* the second is never read */
    uint32_t used = 99;
    CHECK_EQ(ws_http_feed(&p, "x", 1, &used), WS_OK);
    CHECK_EQ(used, 0);
    ws_request req;
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.path, "/a.html") == 0);
    /* a body after the header section is not read either */
    o = feed(&p, "GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\n\r\nGET /smuggled HTTP/1.1\r\n");
    CHECK_EQ(o.result, WS_OK);
    CHECK_EQ(o.used, strlen("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\n\r\n"));
}

static void test_host(void) {
    CHECK_EQ(result_of("GET / HTTP/1.1\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.0\r\n\r\n"), WS_E_INVALID);        /* required for 1.0 too */
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nHost: a\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nhost: b\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost:\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost:   \r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a b\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a/b\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: user@a\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a, b\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost : a\r\n\r\n"), WS_E_INVALID);
    char big[600];
    snprintf(big, sizeof big, "GET / HTTP/1.1\r\nHost: %0*d\r\n\r\n", WS_HTTP_HOST_MAX + 1, 0);
    CHECK_EQ(result_of(big), WS_E_INVALID);
    snprintf(big, sizeof big, "GET / HTTP/1.1\r\nHost: %0*d\r\n\r\n", WS_HTTP_HOST_MAX, 0);
    CHECK_EQ(result_of(big), WS_OK);
    /* an X-Host or Hosts header is not Host */
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nX-Host: a\r\nHosts: b\r\n\r\n"), WS_E_INVALID);
}

static void test_framing(void) {
    /* no request body, no ambiguity between Content-Length and Transfer-Encoding */
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nhello"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0, 0\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: -0\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: +0\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length:\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0 0\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0x0\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 18446744073709551616\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: identity\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\ntransfer-encoding:\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nContent-Length : 0\r\n\r\n"), WS_E_INVALID);
}

static void test_malformed(void) {
    const char* bad[] = {
        "GET  / HTTP/1.1\r\nHost: a\r\n\r\n",           /* two spaces */
        "GET / HTTP/1.1 \r\nHost: a\r\n\r\n",           /* trailing space */
        " GET / HTTP/1.1\r\nHost: a\r\n\r\n",           /* leading space */
        "GET /\r\nHost: a\r\n\r\n",                     /* HTTP/0.9 form */
        "GET / \r\nHost: a\r\n\r\n",
        "GET / HTTP/1.1\nHost: a\r\n\r\n",              /* bare LF */
        "GET / HTTP/1.1\r\nHost: a\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\n\n",
        "GET / HTTP/1.1\r\rHost: a\r\n\r\n",
        "GET / HTTP/2.0\r\nHost: a\r\n\r\n",
        "GET / HTTP/1.10\r\nHost: a\r\n\r\n",
        "GET / http/1.1\r\nHost: a\r\n\r\n",
        "GET / HTTP/1.x\r\nHost: a\r\n\r\n",
        "GET http://a/ HTTP/1.1\r\nHost: a\r\n\r\n",    /* absolute-form */
        "GET * HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET a.html HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a#top HTTP/1.1\r\nHost: a\r\n\r\n",       /* fragment */
        "GET /a\"b HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a<b> HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a\\b HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a\tb HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /caf\xc3\xa9 HTTP/1.1\r\nHost: a\r\n\r\n",  /* raw UTF-8: must be encoded */
        "GET /?a b HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /?a#b HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /%zz HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /%4 HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /?%4 HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /?%g0 HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a%2Fb HTTP/1.1\r\nHost: a\r\n\r\n",      /* encoded separator */
        "GET /a%2fb HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a%00 HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET /a%7F HTTP/1.1\r\nHost: a\r\n\r\n",
        "G(T / HTTP/1.1\r\nHost: a\r\n\r\n",           /* not a token */
        "GET / HTTP/1.1\r\n: a\r\nHost: a\r\n\r\n",    /* empty name */
        "GET / HTTP/1.1\r\nHost: a\r\nBad Name: x\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\nBad(Name): x\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\nNoColon\r\n\r\n",
        "\r\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n",
        "\n",
        "\x16\x03\x01\x02\x00",                        /* a TLS hello on the HTTP port */
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        const int32_t r = result_of(bad[i]);
        if (r != WS_E_INVALID) { printf("FAIL malformed %zu: %d\n", i, r); ++failures; }
        ++checks;
    }
    CHECK_EQ(ws_http_request_status(WS_E_INVALID), 400);
}

static void test_injection(void) {
    /* a bare CR or LF never starts a new header */
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\rX-Injected: 1\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nX-A: a\nHost: b\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nX-A: 1\r\n folded\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nX-A: 1\r\n\tfolded\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\n Host: a\r\n\r\n"), WS_E_INVALID);
    const char nul[] = "GET / HTTP/1.1\r\nHost: a\r\nX-A: a\0b\r\n\r\n";
    static ws_http_parser p;
    const ws_http_limits l = limits_default();
    CHECK_EQ(feed_steps(&p, &l, nul, sizeof nul - 1, 0).result, WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nX-A: a\x01\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\nX-A: a\x7f\r\n\r\n"), WS_E_INVALID);
    /* encoded CR LF in the path */
    CHECK_EQ(result_of("GET /a%0d%0aSet-Cookie:x HTTP/1.1\r\nHost: a\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET /a%0D HTTP/1.1\r\nHost: a\r\n\r\n"), WS_E_INVALID);
    /* in the query it stays encoded, never decoded by the core */
    CHECK_EQ(result_of("GET /a?x=%0d%0a HTTP/1.1\r\nHost: a\r\n\r\n"), WS_OK);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\rb\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("GET / HTTP/1.1\r\nHost: a\r\n\r\r\n"), WS_E_INVALID);
}

static void test_methods(void) {
    const char* other[] = { "POST", "PUT", "DELETE", "OPTIONS", "CONNECT", "TRACE", "PATCH", "get", "Head", "PRI", "M-SEARCH" };
    static ws_http_parser p;
    for (size_t i = 0; i < sizeof other / sizeof other[0]; ++i) {
        char line[128];
        snprintf(line, sizeof line, "%s / HTTP/1.1\r\n", other[i]);
        /* refused at the end of the request line: headers and a body are never read */
        const outcome o = feed(&p, line);
        CHECK_EQ(o.result, WS_E_METHOD);
        CHECK_EQ(o.used, strlen(line));
    }
    CHECK_EQ(ws_http_request_status(WS_E_METHOD), 405);
    /* the HTTP/2 preface is not a method of ours either */
    CHECK_EQ(result_of("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"), WS_E_INVALID);
    CHECK_EQ(result_of("CONNECT a:443 HTTP/1.1\r\nHost: a\r\n\r\n"), WS_E_INVALID);  /* authority-form */
    char m[64];
    snprintf(m, sizeof m, "%0*d / HTTP/1.1\r\nHost: a\r\n\r\n", WS_HTTP_METHOD_MAX + 1, 0);
    CHECK_EQ(result_of(m), WS_E_INVALID);
    snprintf(m, sizeof m, "%0*d / HTTP/1.1\r\n", WS_HTTP_METHOD_MAX, 0);
    CHECK_EQ(result_of(m), WS_E_METHOD);
}

static void test_limits(void) {
    static ws_http_parser p;
    static char buf[20000];
    ws_http_limits l = { 64, 512, 4 };
    /* request line: exactly the limit is fine */
    const char* head = "GET /";
    const char* tail = " HTTP/1.1";
    int fill = 64 - (int)strlen(head) - (int)strlen(tail);
    snprintf(buf, sizeof buf, "%s%0*d%s\r\nHost: a\r\n\r\n", head, fill, 0, tail);
    CHECK_EQ(feed_steps(&p, &l, buf, strlen(buf), 0).result, WS_OK);
    check_fragments(&l, buf, strlen(buf));
    /* one more byte in the target: 414, though the limit is met in the version */
    snprintf(buf, sizeof buf, "%s%0*d%s\r\nHost: a\r\n\r\n", head, fill + 1, 0, tail);
    CHECK_EQ(feed_steps(&p, &l, buf, strlen(buf), 0).result, WS_E_TOO_LONG);
    CHECK_EQ(ws_http_request_status(WS_E_TOO_LONG), 414);
    l.request_line_max = 16;
    CHECK_EQ(feed_steps(&p, &l, "GET /abcdef HTTP/1.1\r\n", 22, 0).result, WS_E_TOO_LONG);
    /* the limit met in the method: a malformed line, 400 */
    CHECK_EQ(feed_steps(&p, &l, "ABCDEFGHIJKLMNOP / HTTP/1.1\r\n", 29, 0).result, WS_E_INVALID);
    l.request_line_max = 64;

    /* decoded path and raw query have their own bounds */
    ws_http_limits wide = { 8192, 512, 4 };
    int n = snprintf(buf, sizeof buf, "GET /");
    for (int i = 0; i < WS_PATH_MAX - 1; ++i) buf[n++] = 'a';
    n += snprintf(buf + n, sizeof buf - n, " HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &wide, buf, (size_t)n, 0).result, WS_OK);
    CHECK_EQ(p.path_length, WS_PATH_MAX);
    n = snprintf(buf, sizeof buf, "GET /");
    for (int i = 0; i < WS_PATH_MAX; ++i) buf[n++] = 'a';
    n += snprintf(buf + n, sizeof buf - n, " HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &wide, buf, (size_t)n, 0).result, WS_E_TOO_LONG);
    /* percent-encoding counts decoded bytes: 1023 "%41" fit */
    n = snprintf(buf, sizeof buf, "GET /");
    for (int i = 0; i < WS_PATH_MAX - 1; ++i) n += snprintf(buf + n, sizeof buf - n, "%%41");
    n += snprintf(buf + n, sizeof buf - n, " HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &wide, buf, (size_t)n, 0).result, WS_OK);
    n = snprintf(buf, sizeof buf, "GET /?");
    for (int i = 0; i < WS_QUERY_MAX + 1; ++i) buf[n++] = 'q';
    n += snprintf(buf + n, sizeof buf - n, " HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &wide, buf, (size_t)n, 0).result, WS_E_TOO_LONG);
    /* too many query parameters for the router */
    n = snprintf(buf, sizeof buf, "GET /?");
    for (int i = 0; i <= WS_PARAMS_MAX; ++i) n += snprintf(buf + n, sizeof buf - n, "k%d=v&", i);
    n += snprintf(buf + n, sizeof buf - n, " HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &wide, buf, (size_t)n, 0).result, WS_OK);
    ws_request req;
    CHECK_EQ(ws_http_request(&p, &req), WS_E_TOO_LONG);

    /* header section: bytes, final CRLF included */
    const char* start = "GET / HTTP/1.1\r\n";
    n = snprintf(buf, sizeof buf, "%sHost: a\r\nX: ", start);
    const int used = n - (int)strlen(start);
    const int pad = 512 - used - 4;     /* "\r\n" of X plus the final "\r\n" */
    for (int i = 0; i < pad; ++i) buf[n++] = 'v';
    n += snprintf(buf + n, sizeof buf - n, "\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &l, buf, (size_t)n, 0).result, WS_OK);
    CHECK_EQ(p.header_bytes, 512);
    n = snprintf(buf, sizeof buf, "%sHost: a\r\nX: ", start);
    for (int i = 0; i < pad + 1; ++i) buf[n++] = 'v';
    n += snprintf(buf + n, sizeof buf - n, "\r\n\r\n");
    CHECK_EQ(feed_steps(&p, &l, buf, (size_t)n, 0).result, WS_E_HEADERS);
    CHECK_EQ(ws_http_request_status(WS_E_HEADERS), 431);
    /* an endless header line stops at the limit, not at the end of memory */
    ws_http_begin(&p, &l, 0);
    uint32_t got;
    int32_t r = ws_http_feed(&p, start, (uint32_t)strlen(start), &got);
    memset(buf, 'x', sizeof buf);
    buf[0] = 'X'; buf[1] = ':';
    r = ws_http_feed(&p, buf, sizeof buf, &got);
    CHECK_EQ(r, WS_E_HEADERS);
    CHECK_EQ(got, 513);
    /* header count */
    n = snprintf(buf, sizeof buf, "%sHost: a\r\nA: 1\r\nB: 2\r\nC: 3\r\n\r\n", start);
    CHECK_EQ(feed_steps(&p, &l, buf, (size_t)n, 0).result, WS_OK);
    n = snprintf(buf, sizeof buf, "%sHost: a\r\nA: 1\r\nB: 2\r\nC: 3\r\nD: 4\r\n\r\n", start);
    CHECK_EQ(feed_steps(&p, &l, buf, (size_t)n, 0).result, WS_E_HEADERS);
    /* the limits come from the configuration */
    ws_config c;
    ws_config_defaults(&c);
    c.request_line_max = 100; c.header_bytes_max = 600; c.header_count_max = 7;
    ws_http_limits from;
    ws_http_limits_from(&c, &from);
    CHECK_EQ(from.request_line_max, 100);
    CHECK_EQ(from.header_bytes_max, 600);
    CHECK_EQ(from.header_count_max, 7);
    ws_http_limits_from(NULL, &from);
    CHECK_EQ(from.request_line_max, WS_REQUEST_LINE_DEF);
}

static void test_decoding(void) {
    static ws_http_parser p;
    ws_request req;
    CHECK_EQ(feed(&p, "GET /a%20b%C3%A9.html HTTP/1.1\r\nHost: a\r\n\r\n").result, WS_OK);
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.path, "/a b\xc3\xa9.html") == 0);
    /* decoded once: "%252e" is "%2e", which the router refuses (it forbids '%') */
    CHECK_EQ(feed(&p, "GET /%252e%252e/x.html HTTP/1.1\r\nHost: a\r\n\r\n").result, WS_OK);
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.path, "/%2e%2e/x.html") == 0);
    /* dot segments reach the router as they are; it refuses them (403) */
    CHECK_EQ(feed(&p, "GET /%2e%2e/etc HTTP/1.1\r\nHost: a\r\n\r\n").result, WS_OK);
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.path, "/../etc") == 0);
    /* the query is kept raw */
    CHECK_EQ(feed(&p, "GET /s?q=%41%2F&x=/?:@ HTTP/1.1\r\nHost: a\r\n\r\n").result, WS_OK);
    CHECK_EQ(ws_http_request(&p, &req), WS_OK);
    CHECK(strcmp(req.query, "q=%41%2F&x=/?:@") == 0);
    CHECK_EQ(feed(&p, "GET /? HTTP/1.1\r\nHost: a\r\n\r\n").result, WS_OK);
    CHECK_EQ(p.has_query, 1);
    CHECK_EQ(p.query_length, 0);
}

static void test_end_and_timeout(void) {
    static ws_http_parser p;
    ws_http_begin(&p, NULL, 0);
    CHECK_EQ(ws_http_end_of_input(&p), WS_E_CANCELLED);
    CHECK_EQ(ws_http_request_status(WS_E_CANCELLED), 0);       /* nothing to answer */
    ws_http_begin(&p, NULL, 0);
    uint32_t used;
    CHECK_EQ(ws_http_feed(&p, "GET / HT", 8, &used), WS_E_AGAIN);
    CHECK_EQ(ws_http_end_of_input(&p), WS_E_INVALID);
    CHECK_EQ(ws_http_feed(&p, "TP/1.1\r\n", 8, &used), WS_E_INVALID);
    CHECK_EQ(used, 0);
    ws_http_begin(&p, NULL, 0);
    CHECK_EQ(ws_http_feed(&p, "GET / HTTP/1.1\r\nHost: a\r\n", 25, &used), WS_E_AGAIN);
    CHECK_EQ(ws_http_expire(&p), WS_E_TIMEOUT);
    CHECK_EQ(ws_http_request_status(WS_E_TIMEOUT), 408);
    CHECK_EQ(ws_http_expire(&p), WS_E_TIMEOUT);
    /* a finished request is not expired afterwards */
    feed(&p, "GET / HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK_EQ(ws_http_expire(&p), WS_OK);
    CHECK_EQ(ws_http_end_of_input(&p), WS_OK);
    CHECK_EQ(ws_http_feed(NULL, "x", 1, &used), WS_E_INVALID);
    ws_http_begin(&p, NULL, 0);
    CHECK_EQ(ws_http_feed(&p, NULL, 1, &used), WS_E_INVALID);
    CHECK_EQ(ws_http_feed(&p, NULL, 0, &used), WS_E_AGAIN);
}

static void test_fragments(void) {
    const ws_http_limits l = limits_default();
    const char* samples[] = {
        "GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "\r\nHEAD /a%20b.css?x=1 HTTP/1.0\r\nHost: h\r\nContent-Length: 0\r\n\r\nrest",
        "GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n",
        "POST /form HTTP/1.1\r\nHost: a\r\nContent-Length: 3\r\n\r\nabc",
        "GET /a%0d HTTP/1.1\r\nHost: a\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: a\r\n folded\r\n\r\n",
        "GET / HTTP/1.1\nHost: a\r\n\r\n",
        "GET /x?y HTTP/1.1\r\nHost: a\rb\r\n\r\n",
    };
    for (size_t i = 0; i < sizeof samples / sizeof samples[0]; ++i)
        check_fragments(&l, samples[i], strlen(samples[i]));
}

/* ---- responses ---- */

static void test_date(void) {
    char d[WS_HTTP_DATE_LEN + 1];
    CHECK_EQ(ws_http_format_date(784111777, d), WS_OK);
    CHECK(strcmp(d, "Sun, 06 Nov 1994 08:49:37 GMT") == 0);     /* RFC 9110 5.6.7 */
    CHECK_EQ(ws_http_format_date(0, d), WS_OK);
    CHECK(strcmp(d, "Thu, 01 Jan 1970 00:00:00 GMT") == 0);
    CHECK_EQ(ws_http_format_date(951782400, d), WS_OK);
    CHECK(strcmp(d, "Tue, 29 Feb 2000 00:00:00 GMT") == 0);
    CHECK_EQ(ws_http_format_date(253402300799LL, d), WS_OK);
    CHECK(strcmp(d, "Fri, 31 Dec 9999 23:59:59 GMT") == 0);
    CHECK_EQ(ws_http_format_date(-1, d), WS_E_RANGE);
    CHECK_EQ(ws_http_format_date(253402300800LL, d), WS_E_RANGE);
    /* against the host's gmtime over a spread of times */
    unsigned long long x = 0x9E3779B97F4A7C15ull;
    for (int i = 0; i < 20000; ++i) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        const time_t t = (time_t)(x % 4102444800ull);       /* up to 2100 */
        struct tm tm;
        gmtime_r(&t, &tm);
        char ref[64];
        strftime(ref, sizeof ref, "%a, %d %b %Y %H:%M:%S GMT", &tm);
        ws_http_format_date((int64_t)t, d);
        if (strcmp(d, ref) != 0) { printf("FAIL date %lld: %s vs %s\n", (long long)t, d, ref); ++failures; break; }
    }
    ++checks;
}

static void test_write(void) {
    char out[WS_HTTP_ERROR_MAX];
    int32_t n = ws_http_write_head(WS_CT_HTML, 1234, 1, 784111777, out, sizeof out);
    const char* expect =
        "HTTP/1.1 200 OK\r\n"
        "Date: Sun, 06 Nov 1994 08:49:37 GMT\r\n"
        "Content-Type: text/html; charset=utf-8\r\n"
        "Content-Length: 1234\r\n"
        "Connection: close\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: SAMEORIGIN\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "\r\n";
    CHECK_EQ(n, strlen(expect));
    CHECK(strcmp(out, expect) == 0);
    n = ws_http_write_head(WS_CT_CSS, 0, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "Content-Type: text/css; charset=utf-8\r\n") && strstr(out, "Content-Length: 0\r\n"));
    CHECK(!strstr(out, "Date:"));
    n = ws_http_write_head(WS_CT_TEXT, 18446744073709551615ull, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "Content-Length: 18446744073709551615\r\n"));
    CHECK_EQ(ws_http_write_head(0, 1, 0, 0, out, sizeof out), WS_E_INVALID);
    CHECK_EQ(ws_http_write_head(WS_CT_COUNT, 1, 0, 0, out, sizeof out), WS_E_INVALID);
    CHECK_EQ(ws_http_write_head(WS_CT_HTML, 1, 0, 0, out, 40), WS_E_TOO_LONG);
    CHECK_EQ(out[0], 0);
    /* a date out of range is left out, not invented */
    n = ws_http_write_head(WS_CT_HTML, 1, 1, -5, out, sizeof out);
    CHECK(n > 0 && !strstr(out, "Date:"));

    n = ws_http_write_error(404, WS_METHOD_GET, 0, 0, out, sizeof out);
    const char* e404 =
        "HTTP/1.1 404 Not Found\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: 14\r\n"
        "Cache-Control: no-store\r\n"
        "Content-Security-Policy: default-src 'none'\r\n"
        "Connection: close\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: SAMEORIGIN\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "\r\n"
        "404 Not Found\n";
    CHECK_EQ(n, strlen(e404));
    CHECK(strcmp(out, e404) == 0);
    /* HEAD: same head, no body */
    n = ws_http_write_error(404, WS_METHOD_HEAD, 0, 0, out, sizeof out);
    CHECK_EQ(n, strlen(e404) - strlen("404 Not Found\n"));
    CHECK(strncmp(out, e404, (size_t)n) == 0);
    n = ws_http_write_error(405, 0, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "HTTP/1.1 405 Method Not Allowed\r\n") && strstr(out, "Allow: GET, HEAD\r\n"));
    const uint16_t statuses[] = { 400, 403, 404, 405, 408, 414, 431, 500, 503 };
    for (size_t i = 0; i < sizeof statuses / sizeof statuses[0]; ++i) {
        n = ws_http_write_error(statuses[i], WS_METHOD_GET, 1, 253402300799LL, out, sizeof out);
        CHECK(n > 0 && n < WS_HTTP_ERROR_MAX);
        char body[64];
        snprintf(body, sizeof body, "\r\n\r\n%u %s\n", statuses[i], ws_http_reason(statuses[i]));
        CHECK(strstr(out, body) != NULL);
        if (statuses[i] != 405) CHECK(!strstr(out, "Allow:"));
        CHECK((strstr(out, "Retry-After: 1\r\n") != NULL) == (statuses[i] == 503));
    }
    CHECK_EQ(ws_http_write_error(200, 0, 0, 0, out, sizeof out), WS_E_INVALID);
    CHECK_EQ(ws_http_write_error(418, 0, 0, 0, out, sizeof out), WS_E_INVALID);
    CHECK_EQ(ws_http_write_error(404, 0, 0, 0, out, 50), WS_E_TOO_LONG);
    CHECK_EQ(ws_http_write_error(404, 0, 0, 0, NULL, 50), WS_E_INVALID);
    CHECK(ws_http_reason(302) == NULL);
    CHECK(strcmp(ws_http_reason(431), "Request Header Fields Too Large") == 0);
    CHECK(strcmp(ws_result_name(WS_E_HEADERS), "headers too large") == 0);
    CHECK_EQ(ws_http_status(WS_E_HEADERS), 431);
}

static void test_exchange_head(void) {
    char out[WS_HTTP_ERROR_MAX];
    ws_exchange x;
    memset(&x, 0, sizeof x);
    x.state = WS_X_DONE;
    x.result = WS_OK;
    x.method = WS_METHOD_HEAD;
    x.head.content_type = WS_CT_CSS;
    x.head.content_length = 77;
    int32_t n = ws_http_exchange_head(&x, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "HTTP/1.1 200 OK\r\n") && strstr(out, "Content-Length: 77\r\n"));
    x.state = WS_X_STREAMING;
    x.method = WS_METHOD_GET;
    CHECK(ws_http_exchange_head(&x, 0, 0, out, sizeof out) > 0);
    x.state = WS_X_FAILED;
    x.result = WS_E_FORBIDDEN;
    n = ws_http_exchange_head(&x, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "HTTP/1.1 403 Forbidden\r\n") && strstr(out, "403 Forbidden\n"));
    x.result = WS_E_HANDLER;
    n = ws_http_exchange_head(&x, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "HTTP/1.1 500 Internal Server Error\r\n"));
    x.method = WS_METHOD_HEAD;
    x.result = WS_E_NOT_FOUND;
    n = ws_http_exchange_head(&x, 0, 0, out, sizeof out);
    CHECK(n > 0 && strstr(out, "404 Not Found\r\n") && !strstr(out, "404 Not Found\n"));
    CHECK_EQ(ws_http_exchange_head(NULL, 0, 0, out, sizeof out), WS_E_INVALID);
}

/* ---- fuzz ---- */

static unsigned long long rng;
static unsigned rnd(unsigned n) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return n ? (unsigned)(rng % n) : 0;
}

static int allowed_result(int32_t r) {
    return r == WS_E_AGAIN || r == WS_OK || r == WS_E_INVALID || r == WS_E_METHOD ||
           r == WS_E_TOO_LONG || r == WS_E_HEADERS;
}

static void test_fuzz(unsigned long long seed, int rounds) {
    static const char* corpus[] = {
        "GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "HEAD /a/b.css?x=1&y=%41 HTTP/1.0\r\nHost: [::1]:8080\r\nContent-Length: 0\r\n\r\n",
        "\r\nGET /%C3%A9t%C3%A9.html HTTP/1.1\r\nHost: a\r\nUser-Agent: fuzz\r\nAccept: text/html\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
    };
    static const char pieces[] = "\r\n :%/?#\t\0\x7f\x80Hh0";
    static char buf[2048];
    static ws_http_parser a, b;
    ws_http_limits limits[] = { limits_default(), { 64, 96, 3 }, { 8192, 16384, 64 } };
    rng = seed ? seed : 1;
    int accepted = 0;
    for (int round = 0; round < rounds; ++round) {
        size_t n;
        if (rnd(10) == 0) {             /* pure noise */
            n = rnd(300);
            for (size_t i = 0; i < n; ++i) buf[i] = (char)rnd(256);
        } else {
            const char* s = corpus[rnd(sizeof corpus / sizeof corpus[0])];
            n = strlen(s);
            memcpy(buf, s, n);
            const unsigned edits = 1 + rnd(4);
            for (unsigned e = 0; e < edits; ++e) {
                const size_t at = n ? rnd((unsigned)n) : 0;
                switch (rnd(5)) {
                case 0: if (n) buf[at] = (char)rnd(256); break;
                case 1: if (n) buf[at] = pieces[rnd(sizeof pieces - 1)]; break;
                case 2: if (n < sizeof buf - 1) { memmove(buf + at + 1, buf + at, n - at); buf[at] = pieces[rnd(sizeof pieces - 1)]; ++n; } break;
                case 3: if (n) { memmove(buf + at, buf + at + 1, n - at - 1); --n; } break;
                default: {  /* duplicate a span: repeated headers, long lines */
                    const size_t len = 1 + rnd(40);
                    if (at + len <= n && n + len < sizeof buf) {
                        memmove(buf + at + len, buf + at, n - at);
                        n += len;
                    }
                }
                }
            }
        }
        const ws_http_limits* l = &limits[rnd(3)];
        const outcome whole = feed_steps(&a, l, buf, n, 0);
        const outcome split = feed_steps(&b, l, buf, n, 1 + rnd(7));
        if (!allowed_result(whole.result) || whole.result != split.result || whole.used != split.used ||
            whole.used > n || (whole.result != WS_E_AGAIN && whole.used != a.consumed)) {
            printf("FAIL fuzz seed %llu round %d: %d/%u vs %d/%u\n", seed, round,
                   whole.result, whole.used, split.result, split.used);
            ++failures;
            return;
        }
        if (whole.result == WS_OK) {
            ++accepted;
            ws_request req;
            const int32_t r = ws_http_request(&a, &req);
            int ok = (r == WS_OK || r == WS_E_TOO_LONG) && a.host_length > 0 &&
                     a.path_length >= 1 && a.path_length <= WS_PATH_MAX && a.path[0] == '/' &&
                     (a.method == WS_METHOD_GET || a.method == WS_METHOD_HEAD);
            for (uint16_t i = 0; ok && i < a.path_length; ++i) {
                const unsigned char c = (unsigned char)a.path[i];
                if (c < 0x20 || c == 0x7F) ok = 0;
            }
            for (uint16_t i = 0; ok && i < a.host_length; ++i)
                if ((unsigned char)a.host[i] <= ' ' || a.host[i] == '/') ok = 0;
            if (!ok) { printf("FAIL fuzz seed %llu round %d: accepted a bad request\n", seed, round); ++failures; return; }
        }
        /* the writer never depends on request bytes: spot check */
        if (round % 1000 == 0) {
            char out[WS_HTTP_ERROR_MAX];
            const uint16_t st = ws_http_request_status(whole.result);
            if (st) CHECK(ws_http_write_error(st, a.method, 0, 0, out, sizeof out) > 0);
        }
    }
    ++checks;
    CHECK(accepted > 0);
    printf("ws_http fuzz: seed %llu, %d rounds, %d accepted\n", seed, rounds, accepted);
}

int main(int argc, char** argv) {
    const unsigned long long seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 0x5eed616ull;
    test_get_head();
    test_pipelining();
    test_host();
    test_framing();
    test_malformed();
    test_injection();
    test_methods();
    test_limits();
    test_decoding();
    test_end_and_timeout();
    test_fragments();
    test_date();
    test_write();
    test_exchange_head();
    test_fuzz(seed, 200000);
    printf("ws_http: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
