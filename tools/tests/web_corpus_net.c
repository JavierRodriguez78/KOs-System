/* The URL and HTTP half of web_corpus_test.c (#173): those modules use the
 * host's <stdint.h>, the DOM and CSS the kernel's, so they cannot share a
 * translation unit. */
#include "web_corpus.h"
#include "web_http.h"
#include "web_url.h"

#include <stdio.h>
#include <string.h>

static web_http_client client;
static unsigned char http_body[64 * 1024];

/* ---- HTTP -------------------------------------------------------------- */

struct wire { const unsigned char *bytes; size_t length, at; uint64_t time; int stall, cancel; };

static int wire_send(void *p, const unsigned char *b, size_t n) {
    (void)p; (void)b;
    if (n > WEB_HTTP_IO_MAX) return -100;
    return below(5) == 0 ? WEB_HTTP_IO_WAIT : (int)(n > 1 ? 1 + below((uint32_t)n) : n);
}
static int wire_recv(void *p, unsigned char *b, size_t n) {
    struct wire *w = p;
    if (n > WEB_HTTP_IO_MAX) return -100;
    if (w->stall || below(4) == 0) return WEB_HTTP_IO_WAIT;
    if (w->at == w->length) return 0;
    size_t take = 1 + below((uint32_t)(n < 64 ? n : 64));
    if (take > w->length - w->at) take = w->length - w->at;
    memcpy(b, w->bytes + w->at, take);
    w->at += take;
    return (int)take;
}
static int wire_now(void *p, uint64_t *out) { struct wire *w = p; *out = w->time += 10; return 0; }
static int wire_cancelled(void *p) { return ((struct wire *)p)->cancel; }

static int http_run(struct wire *w, size_t capacity, uint64_t timeout_us) {
    const web_http_io io = {w, wire_send, wire_recv, wire_now, wire_cancelled};
    static const char url[] = "http://example.org/corpus";
    int r = web_http_begin(&client, &io, WEB_HTTP_GET, url, sizeof url - 1, http_body, capacity, timeout_us);
    for (unsigned steps = 0; r == WEB_HTTP_MORE; ++steps) {
        if (steps > 4000000u) { FAIL("client did not finish"); return WEB_HTTP_MORE; }
        r = web_http_step(&client);
    }
    return r;
}

static int http_declared(int r) {
    return r == WEB_HTTP_DONE || r == WEB_HTTP_INVALID || r == WEB_HTTP_LIMIT || r == WEB_HTTP_UNSUPPORTED ||
           r == WEB_HTTP_TIMEOUT || r == WEB_HTTP_CANCELLED || r == WEB_HTTP_TRANSPORT ||
           r == WEB_HTTP_TRUNCATED || r == WEB_HTTP_POLICY;
}

void corpus_http(const unsigned char *bytes, size_t length, enum expect expect) {
    const double start = now_s();
    struct wire w = {bytes, length, 0, 0, 0, 0};
    const int r = http_run(&w, sizeof http_body, 30000000u);
    if (!http_declared(r)) FAIL("undeclared http result %d", r);
    else if (r == WEB_HTTP_DONE) {
        if (expect == BAD || expect == LIMIT) FAIL("response accepted, expected a failure");
        if (client.response.body_len > sizeof http_body) FAIL("body %zu", client.response.body_len);
    } else {
        if (expect == OK) FAIL("http result %d, expected success", r);
        if (expect == LIMIT && r != WEB_HTTP_LIMIT) FAIL("http result %d, expected LIMIT", r);
        if (client.response.body_len) FAIL("failed response kept a %zu-byte body", client.response.body_len);
    }
    timed(start);
}

/* ---- URLs -------------------------------------------------------------- */

static struct web_url base;

void corpus_url(const char *text, size_t length, enum expect expect) {
    const double start = now_s();
    struct web_url out;
    memset(&out, 0x5a, sizeof out);
    const struct web_url before = out;
    enum web_url_result r = web_url_parse(text, length, &base, &out);
    if (r == WEB_URL_OK) {
        if (!memchr(out.host, 0, sizeof out.host) || !memchr(out.path, 0, sizeof out.path) ||
            !memchr(out.query, 0, sizeof out.query) || !memchr(out.fragment, 0, sizeof out.fragment))
            FAIL("unterminated component");
        r = web_url_check(WEB_URL_USER_NAVIGATION, NULL, NULL, &out, 0);
    } else if (memcmp(&out, &before, sizeof out)) FAIL("failed parse changed its output");
    if (r > WEB_URL_REDIRECT_LIMIT) FAIL("undeclared url result %d", r);
    if (expect == OK && r != WEB_URL_OK) FAIL("refused (%d): %.*s", r, (int)length, text);
    if (expect == BAD && r == WEB_URL_OK) FAIL("accepted: %.*s", (int)length, text);
    timed(start);
}

void corpus_url_lines(char *text, size_t length) {
    char *end = text + length;
    for (char *line = text; line < end;) {
        char *nl = memchr(line, '\n', (size_t)(end - line));
        if (!nl) nl = end;
        if (*line != '#' && nl > line) {
            enum expect e = !strncmp(line, "ok ", 3) ? OK : !strncmp(line, "bad ", 4) ? BAD : ANY;
            char *u = e == OK ? line + 3 : e == BAD ? line + 4 : line;
            corpus_url(u, (size_t)(nl - u), e);
        }
        line = nl + 1;
    }
}


int corpus_net_init(void) {
    return web_url_parse("https://example.org/dir/page?q=1#f", 34, NULL, &base) == WEB_URL_OK;
}

static size_t repeat(char *big, size_t cap, const char *head, const char *unit, unsigned times, const char *tail) {
    size_t n = 0;
    n += (size_t)snprintf(big + n, cap - n, "%s", head);
    for (unsigned i = 0; i < times && n + strlen(unit) + strlen(tail) < cap; ++i)
        n += (size_t)snprintf(big + n, cap - n, "%s", unit);
    n += (size_t)snprintf(big + n, cap - n, "%s", tail);
    return n;
}

void corpus_net_generated(char *big, size_t cap) {
    current = "generated: URL over WEB_URL_INPUT_MAX";
    {
        size_t n = (size_t)snprintf(big, cap, "https://example.org/");
        memset(big + n, 'c', WEB_URL_INPUT_MAX); n += WEB_URL_INPUT_MAX;
        corpus_url(big, n, BAD);
    }

    current = "generated: header block over WEB_HTTP_HEADER_MAX";
    {
        /* Long fields the client skips unread (#174): the block's bound still holds */
        static char field[2048 + 16];
        memcpy(field, "X-Filler: ", 10);
        memset(field + 10, 'f', 2048);
        memcpy(field + 2058, "\r\n", 3);
        size_t n = repeat(big, cap, "HTTP/1.1 200 OK\r\n", field,
                          WEB_HTTP_HEADER_MAX / 2048 + 1, "Content-Length: 0\r\n\r\n");
        corpus_http((const unsigned char *)big, n, LIMIT);
    }

    current = "generated: body over the caller's capacity";
    {
        size_t n = (size_t)snprintf(big, cap, "HTTP/1.1 200 OK\r\nContent-Length: %zu\r\n\r\n",
                                    sizeof http_body + 1);
        memset(big + n, 'd', sizeof http_body + 1); n += sizeof http_body + 1;
        corpus_http((const unsigned char *)big, n, LIMIT);
    }

    current = "generated: a server that never answers stops at the timeout";
    {
        const double start = now_s();
        struct wire w = {(const unsigned char *)"", 0, 0, 0, 1, 0};
        int r = http_run(&w, sizeof http_body, 50000u);
        if (r != WEB_HTTP_TIMEOUT) FAIL("result %d, expected TIMEOUT", r);
        timed(start);
    }

    current = "generated: a cancelled load stops at once";
    {
        const double start = now_s();
        struct wire w = {(const unsigned char *)"", 0, 0, 0, 1, 1};
        int r = http_run(&w, sizeof http_body, 30000000u);
        if (r != WEB_HTTP_CANCELLED) FAIL("result %d, expected CANCELLED", r);
        timed(start);
    }
}
