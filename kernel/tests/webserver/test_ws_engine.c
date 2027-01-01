/* Host tests for the web server configuration and engine (#614):
 * kernel/user/webserver/ws_config.c and ws_engine.c with fake adapters.
 * Build: cc -std=c11 -I kernel/user/webserver this file + both sources. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ws_config.h"
#include "ws_engine.h"

static int failures, checks;
#define CHECK(cond) do { ++checks; if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)
#define CHECK_EQ(a, b) do { ++checks; long long va_ = (long long)(a), vb_ = (long long)(b); \
    if (va_ != vb_) { printf("FAIL %s:%d: %s == %s (%lld vs %lld)\n", __FILE__, __LINE__, #a, #b, va_, vb_); ++failures; } } while (0)

static const char sample[] =
    "# KOs web server\r\n"
    "format = kos-webserver 1\r\n"
    "\n"
    "root = /home/users/1000/www   # the site\n"
    "listen = 127.0.0.1\n"
    "expose = loopback\n"
    "http = on\n"
    "http_port = 8080\n"
    "https = on\n"
    "https_port = 8443\n"
    "tls_min = 1.3\n"
    "certificate = site-2027\n"
    "\tmax_connections\t=\t8\n"
    "buffer_bytes = 8192\n"
    "handlers = static , other-1\n";

static int32_t parse(const char* text, ws_config* c, ws_diag* d) {
    return ws_config_parse(text, strlen(text), c, d);
}

/* parse "format line + one extra line" and return the diagnostic */
static ws_diag parse_line(const char* line) {
    char text[1024];
    snprintf(text, sizeof text, "format = kos-webserver 1\n%s\n", line);
    ws_config c;
    ws_config_defaults(&c);
    ws_diag d = { 99, 99, 99 };
    parse(text, &c, &d);
    return d;
}

static void test_defaults(void) {
    ws_config c;
    ws_config_defaults(&c);
    ws_diag d;
    CHECK_EQ(ws_config_validate(&c, &d), WS_OK);
    CHECK_EQ(c.http_enabled, 0);
    CHECK_EQ(c.https_enabled, 0);
    CHECK_EQ(c.listen_addr, 0x7F000001u);
    CHECK_EQ(c.expose, WS_EXPOSE_LOOPBACK);
    CHECK_EQ(c.http_port, 8080);
    CHECK_EQ(c.https_port, 8443);
    CHECK_EQ(c.tls_min, WS_TLS_13);
    CHECK_EQ(c.root[0], 0);
    CHECK_EQ(c.handler_count, 1);
    CHECK(strcmp(c.handlers[0], "static") == 0);
    CHECK(ws_config_memory(&c) <= WS_MEMORY_BUDGET);
}

static void test_parse_sample(void) {
    ws_config c;
    ws_diag d;
    CHECK_EQ(parse(sample, &c, &d), WS_OK);
    CHECK(strcmp(c.root, "/home/users/1000/www") == 0);
    CHECK_EQ(c.http_enabled, 1);
    CHECK_EQ(c.https_enabled, 1);
    CHECK(strcmp(c.certificate, "site-2027") == 0);
    CHECK_EQ(c.max_connections, 8);
    CHECK_EQ(c.buffer_bytes, 8192);
    CHECK_EQ(c.handler_count, 2);
    CHECK(strcmp(c.handlers[1], "other-1") == 0);
    CHECK_EQ(c.header_count_max, WS_HEADER_COUNT_DEF);  /* not given: default */

    /* canonical text parses back to the same configuration, twice identical */
    char text[WS_CONFIG_TEXT_MAX], again[WS_CONFIG_TEXT_MAX];
    int32_t n = ws_config_format(&c, text, sizeof text);
    CHECK(n > 0 && (size_t)n == strlen(text));
    ws_config back;
    CHECK_EQ(parse(text, &back, &d), WS_OK);
    CHECK(memcmp(&back, &c, sizeof c) == 0);
    CHECK_EQ(ws_config_format(&back, again, sizeof again), n);
    CHECK(strcmp(text, again) == 0);
    CHECK_EQ(ws_config_format(&c, text, (size_t)n), WS_E_TOO_LONG);   /* no room for the NUL */
    CHECK_EQ(ws_config_format(&c, text, (size_t)n + 1), n);

    /* defaults format too (empty root and certificate) */
    ws_config def;
    ws_config_defaults(&def);
    n = ws_config_format(&def, text, sizeof text);
    CHECK(n > 0);
    CHECK(strstr(text, "root =\n") != NULL);
    CHECK(strstr(text, "http = off\n") != NULL);
    CHECK_EQ(parse(text, &back, &d), WS_OK);
    CHECK(memcmp(&back, &def, sizeof def) == 0);
}

typedef struct { const char* line; int32_t code; uint8_t field; } line_case;

static void test_rejections(void) {
    static const line_case cases[] = {
        { "colour = blue", WS_E_KEY, WS_F_NONE },
        { "root", WS_E_INVALID, WS_F_NONE },
        { "http = yes", WS_E_INVALID, WS_F_HTTP },
        { "http = ON", WS_E_INVALID, WS_F_HTTP },
        { "expose = world", WS_E_INVALID, WS_F_EXPOSE },
        { "http_port = 0", WS_E_PORT, WS_F_HTTP_PORT },
        { "http_port = 65536", WS_E_RANGE, WS_F_HTTP_PORT },
        { "http_port = -1", WS_E_INVALID, WS_F_HTTP_PORT },
        { "http_port = 0x50", WS_E_INVALID, WS_F_HTTP_PORT },
        { "http_port = ", WS_E_INVALID, WS_F_HTTP_PORT },
        { "http_port = 80", WS_E_PORT, WS_F_HTTP_PORT },
        { "https_port = 443", WS_E_PORT, WS_F_HTTPS_PORT },
        { "https_port = 8080", WS_E_DUPLICATE, WS_F_HTTPS_PORT },
        { "max_connections = 0", WS_E_RANGE, WS_F_MAX_CONNECTIONS },
        { "max_connections = 17", WS_E_RANGE, WS_F_MAX_CONNECTIONS },
        { "max_connections = 99999999999", WS_E_RANGE, WS_F_MAX_CONNECTIONS },
        { "max_connections = 4294967296", WS_E_RANGE, WS_F_MAX_CONNECTIONS },
        { "buffer_bytes = 1023", WS_E_RANGE, WS_F_BUFFER },
        { "buffer_bytes = 16385", WS_E_RANGE, WS_F_BUFFER },
        { "request_line_max = 63", WS_E_RANGE, WS_F_REQUEST_LINE },
        { "request_line_max = 8192", WS_E_LIMIT, WS_F_REQUEST_LINE },  /* > header bytes 4096 */
        { "header_bytes_max = 16385", WS_E_RANGE, WS_F_HEADER_BYTES },
        { "header_count_max = 65", WS_E_RANGE, WS_F_HEADER_COUNT },
        { "header_timeout_ms = 99", WS_E_RANGE, WS_F_HEADER_TIMEOUT },
        { "send_timeout_ms = 300001", WS_E_RANGE, WS_F_SEND_TIMEOUT },
        { "file_bytes_max = 0", WS_E_RANGE, WS_F_FILE_BYTES },
        { "file_bytes_max = 67108865", WS_E_RANGE, WS_F_FILE_BYTES },
        { "tls_min = 1.2", WS_E_TLS, WS_F_TLS_MIN },
        { "https = on", WS_E_NO_ROOT, WS_F_ROOT },
        { "certificate = my site", WS_E_INVALID, WS_F_CERTIFICATE },
        { "certificate = ../key", WS_E_INVALID, WS_F_CERTIFICATE },
        { "certificate = abcdefghijklmnopqrstuvwxyz0123456", WS_E_TOO_LONG, WS_F_CERTIFICATE },
        { "privileged_ports = maybe", WS_E_INVALID, WS_F_PRIVILEGED },
        { "handlers =", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = static,", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = static,,php", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = static static", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = static,static", WS_E_DUPLICATE, WS_F_HANDLERS },
        { "handlers = Static", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = php.so", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = a,b,c,d,e,f,g,h,i", WS_E_HANDLER, WS_F_HANDLERS },
        { "handlers = abcdefghijklmnop", WS_E_HANDLER, WS_F_HANDLERS },
        { "format = kos-webserver 1", WS_E_DUPLICATE, WS_F_FORMAT },
        { "listen = 256.0.0.1", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 127.0.0.01", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 127.0.1", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 127.0.0.1.5", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 127. 0.0.1", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = localhost", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 0127.0.0.1", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 224.0.0.1", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 255.255.255.255", WS_E_ADDRESS, WS_F_LISTEN },
        { "listen = 0.1.2.3", WS_E_ADDRESS, WS_F_LISTEN },
        /* leaving loopback needs `expose` (safe mode) */
        { "listen = 192.168.1.10", WS_E_EXPOSE, WS_F_EXPOSE },
        { "listen = 0.0.0.0", WS_E_EXPOSE, WS_F_EXPOSE },
        { "expose = lan", WS_E_EXPOSE, WS_F_EXPOSE },
        { "root = /", WS_E_ROOT, WS_F_ROOT },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        ws_diag d = parse_line(cases[i].line);
        if (d.code != cases[i].code || d.field != cases[i].field) {
            printf("FAIL rejection \"%s\": code %d field %u line %u, want code %d field %u\n",
                   cases[i].line, d.code, d.field, d.line, cases[i].code, cases[i].field);
            ++failures;
        }
        ++checks;
    }

    /* pairs that are accepted */
    static const char* const ok[] = {
        "listen = 192.168.1.10\nexpose = lan",
        "listen = 0.0.0.0\nexpose = all",
        "listen = 127.1.2.3",
        "http_port = 80\nprivileged_ports = allow",
        "https_port = 443\nprivileged_ports = allow",
        "request_line_max = 8192\nheader_bytes_max = 8192",
        "handlers = static,php",
        "max_connections = 16\nbuffer_bytes = 8192\nheader_bytes_max = 8192",
    };
    for (size_t i = 0; i < sizeof ok / sizeof ok[0]; ++i) {
        ws_diag d = parse_line(ok[i]);
        if (d.code != WS_OK) { printf("FAIL accept \"%s\": %d field %u\n", ok[i], d.code, d.field); ++failures; }
        ++checks;
    }
    /* a LAN address said as "all" and every interface said as "lan" disagree */
    CHECK_EQ(parse_line("listen = 192.168.1.10\nexpose = all").code, WS_E_EXPOSE);
    CHECK_EQ(parse_line("listen = 0.0.0.0\nexpose = lan").code, WS_E_EXPOSE);
    /* buffers of every connection over the memory budget */
    ws_diag d = parse_line("max_connections = 16\nbuffer_bytes = 16384\nheader_bytes_max = 16384");
    CHECK_EQ(d.code, WS_E_LIMIT);
    CHECK_EQ(d.field, WS_F_MAX_CONNECTIONS);
    /* HTTPS needs a certificate name; with one it is accepted */
    d = parse_line("root = /srv/site\nhttps = on");
    CHECK_EQ(d.code, WS_E_TLS);
    CHECK_EQ(d.field, WS_F_CERTIFICATE);
    CHECK_EQ(parse_line("root = /srv/site\nhttps = on\ncertificate = site").code, WS_OK);
    /* a value the parser refuses carries its line; a rule checked on the
     * whole configuration afterwards carries line 0 */
    CHECK_EQ(parse_line("http_port = x").line, 2);
    CHECK_EQ(parse_line("listen = 0.0.0.0").line, 0);
    /* duplicate key reports the line of the second one */
    d = parse_line("http = on\nroot = /srv/a\nhttp = off");
    CHECK_EQ(d.code, WS_E_DUPLICATE);
    CHECK_EQ(d.field, WS_F_HTTP);
    CHECK_EQ(d.line, 4);
}

static void test_roots(void) {
    static const char* const good[] = {
        "/home/users/1000/www", "/home/users/0/site/public", "/HOME/Users/7/www",
        "/srv/www", "/srv/my_site-2/html", "/srv/a.b",
    };
    static const char* const bad[] = {
        "/", "/home", "/home/users", "/home/users/1000", "/home/users/1000/",
        "/home/users/abc/www", "/home/users/12345678901/www", "/home/other/www",
        "/srv", "/srv/", "/etc", "/etc/www", "/bin/www", "/var/lib/www", "/var/www",
        "/tmp/www", "www", "srv/www", "/srv//www", "/srv/./www", "/srv/../etc",
        "/srv/www/..", "/home/users/1000/.ssh", "/home/users/1000/www/.kos",
        "/srv/w ww", "/srv/w\\ww", "/srv/w%2fww", "/srv/w:ww", "/srv/www?x",
        "/srv/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",  /* 64-byte component */
        "/home/users/../users/1/www",
    };
    for (size_t i = 0; i < sizeof good / sizeof good[0]; ++i) {
        ws_config c;
        ws_config_defaults(&c);
        strcpy(c.root, good[i]);
        int32_t r = ws_config_validate(&c, NULL);
        if (r) { printf("FAIL root \"%s\" refused: %d\n", good[i], r); ++failures; }
        ++checks;
    }
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        ws_config c;
        ws_config_defaults(&c);
        strcpy(c.root, bad[i]);
        ws_diag d;
        int32_t r = ws_config_validate(&c, &d);
        if (r != WS_E_ROOT || d.field != WS_F_ROOT) { printf("FAIL root \"%s\" accepted or wrong: %d\n", bad[i], r); ++failures; }
        ++checks;
    }
    /* longest allowed root and one past it through the text parser */
    char text[512], root[200];
    memset(root, 0, sizeof root);
    strcpy(root, "/srv/");
    while (strlen(root) < WS_ROOT_MAX) strcat(root, strlen(root) % 60 == 0 ? "/" : "a");
    root[WS_ROOT_MAX] = 0;
    if (root[WS_ROOT_MAX - 1] == '/') root[WS_ROOT_MAX - 1] = 'a';
    snprintf(text, sizeof text, "format = kos-webserver 1\nroot = %s\n", root);
    ws_config c;
    ws_diag d;
    CHECK_EQ(parse(text, &c, &d), WS_OK);
    snprintf(text, sizeof text, "format = kos-webserver 1\nroot = %sa\n", root);
    CHECK_EQ(parse(text, &c, &d), WS_E_TOO_LONG);
    CHECK_EQ(d.field, WS_F_ROOT);
}

static void test_format_header(void) {
    ws_config c, keep;
    ws_config_defaults(&c);
    strcpy(c.root, "/srv/keep");
    keep = c;
    ws_diag d;
    static const char* const bad[] = {
        "", "\n\n# only comments\n", "root = /srv/a\nformat = kos-webserver 1\n",
        "format = kos-webserver 2\n", "format = kos-webserver\n", "format = kos-webserver 1x\n",
        "format = apache 1\n", "format=kos-webserver  1\n", "format = KOS-WEBSERVER 1\n",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        int32_t r = parse(bad[i], &c, &d);
        if (r != WS_E_FORMAT || d.field != WS_F_FORMAT) { printf("FAIL format case %zu: %d\n", i, r); ++failures; }
        ++checks;
    }
    CHECK(memcmp(&c, &keep, sizeof c) == 0);   /* every failure left the last valid one */
    CHECK_EQ(parse("format=kos-webserver 1", &c, &d), WS_OK);   /* no newline at the end, no spaces */

    /* bytes that are not plain text */
    const char nul[] = "format = kos-webserver 1\nroot = /srv/a\0b\n";
    c = keep;
    CHECK_EQ(ws_config_parse(nul, sizeof nul - 1, &c, &d), WS_E_INVALID);
    CHECK_EQ(d.line, 2);
    CHECK_EQ(parse("format = kos-webserver 1\nroot = /srv/\x01\n", &c, &d), WS_E_INVALID);
    CHECK_EQ(parse("format = kos-webserver 1\nroot = /srv/caf\xc3\xa9\n", &c, &d), WS_E_INVALID);
    CHECK_EQ(parse("format = kos-webserver 1\rroot = /srv/a\n", &c, &d), WS_E_INVALID);  /* lone CR */
    CHECK(memcmp(&c, &keep, sizeof c) == 0);

    /* sizes */
    char big[WS_CONFIG_TEXT_MAX + 2];
    memset(big, '#', sizeof big);
    memcpy(big, "format = kos-webserver 1\n", 25);
    for (size_t i = 100; i < sizeof big; i += 100) big[i] = '\n';
    CHECK_EQ(ws_config_parse(big, WS_CONFIG_TEXT_MAX, &c, &d), WS_OK);
    CHECK_EQ(ws_config_parse(big, WS_CONFIG_TEXT_MAX + 1, &c, &d), WS_E_TOO_LONG);
    char line[400];
    memset(line, ' ', sizeof line);
    memcpy(line, "format = kos-webserver 1\n# ", 27);
    line[25 + 256] = '\n';
    CHECK_EQ(ws_config_parse(line, 25 + 255, &c, &d), WS_OK);
    CHECK_EQ(ws_config_parse(line, 25 + 256, &c, &d), WS_E_TOO_LONG);
    CHECK_EQ(d.line, 2);
    CHECK_EQ(ws_config_parse(NULL, 0, &c, &d), WS_E_INVALID);
}

/* The IPC record must be the same bytes on every architecture: these are
 * the default configuration's bytes, checked field by field. */
static void test_wire(void) {
    ws_config c, back;
    ws_config_defaults(&c);
    uint8_t w[WS_CONFIG_WIRE_SIZE];
    CHECK_EQ(ws_config_encode(&c, w), WS_OK);
    static const uint8_t head[] = { 'K', 'W', 'S', 'C', 1, 0, 0x58, 0x01 };
    CHECK(memcmp(w, head, sizeof head) == 0);
    CHECK_EQ(w[8], 0);                                       /* empty root */
    static const uint8_t addr[] = { 1, 0, 0, 0x7F, 0, 0, 0, 0, 0x90, 0x1F, 0xFB, 0x20, 0x04, 0x03 };
    CHECK(memcmp(w + 136, addr, sizeof addr) == 0);          /* 127.0.0.1, flags, 8080, 8443, TLS 1.3 */
    static const uint8_t lim[] = { 4, 0, 0, 0, 0, 0x10, 0, 0, 0, 4, 0, 0, 0, 0x10, 0, 0,
                                   32, 0, 0, 0, 0x10, 0x27, 0, 0, 0x30, 0x75, 0, 0, 0, 0, 0x40, 0 };
    CHECK(memcmp(w + 182, lim, sizeof lim) == 0);
    CHECK_EQ(w[214], 1);
    CHECK(memcmp(w + 215, "static\0\0\0\0\0\0\0\0\0\0", 16) == 0);
    for (size_t i = 231; i < WS_CONFIG_WIRE_SIZE; ++i) CHECK_EQ(w[i], 0);
    unsigned sum = 0;
    for (size_t i = 0; i < sizeof w; ++i) sum = sum * 31u + w[i];
    CHECK_EQ(sum, 0x5DB87AC2u);                              /* golden: same on i386 and x86-64 */

    ws_diag d;
    CHECK_EQ(ws_config_decode(w, sizeof w, &back, &d), WS_OK);
    CHECK(memcmp(&back, &c, sizeof c) == 0);

    ws_config s;
    CHECK_EQ(parse(sample, &s, &d), WS_OK);
    CHECK_EQ(ws_config_encode(&s, w), WS_OK);
    CHECK_EQ(ws_config_decode(w, sizeof w, &back, &d), WS_OK);
    CHECK(memcmp(&back, &s, sizeof s) == 0);

    /* malformed records leave the output untouched */
    ws_config keep = c;
    uint8_t m[WS_CONFIG_WIRE_SIZE + 1];
    struct { size_t at; uint8_t v; int32_t code; } t[] = {
        { 0, 'X', WS_E_FORMAT }, { 4, 2, WS_E_VERSION }, { 6, 0x57, WS_E_FORMAT },
        { 343, 1, WS_E_FORMAT },                              /* reserved */
        { 8 + 30, 'x', WS_E_INVALID },                        /* byte after the root's NUL */
        { 214, 9, WS_E_HANDLER },                             /* too many handlers */
        { 215 + 16 * 5, 'x', WS_E_FORMAT },                   /* junk in an unused handler slot */
        { 145, 0, WS_E_PORT },                                /* http port 144: privileged */
        { 140, 3, WS_E_INVALID },                             /* expose out of range */
        { 141, 2, WS_E_INVALID },                             /* boolean 2 */
    };
    ws_config_encode(&s, w);
    for (size_t i = 0; i < sizeof t / sizeof t[0]; ++i) {
        memcpy(m, w, sizeof w);
        m[t[i].at] = t[i].v;
        back = keep;
        int32_t r = ws_config_decode(m, sizeof w, &back, &d);
        if (r != t[i].code || memcmp(&back, &keep, sizeof keep)) {
            printf("FAIL wire case %zu: %d (want %d)\n", i, r, t[i].code); ++failures;
        }
        ++checks;
    }
    memcpy(m, w, sizeof w);
    memset(m + 8, 'a', 128);                                  /* root without NUL */
    CHECK_EQ(ws_config_decode(m, sizeof w, &back, &d), WS_E_INVALID);
    CHECK_EQ(ws_config_decode(w, sizeof w - 1, &back, &d), WS_E_FORMAT);
    memcpy(m, w, sizeof w);
    CHECK_EQ(ws_config_decode(m, sizeof w + 1, &back, &d), WS_E_FORMAT);
    CHECK(memcmp(&back, &keep, sizeof keep) == 0);

    /* every single-bit change: refused with the output intact, or accepted
     * and canonical (re-encodes to exactly those bytes) */
    unsigned accepted = 0;
    for (size_t i = 0; i < WS_CONFIG_WIRE_SIZE; ++i)
        for (int bit = 0; bit < 8; ++bit) {
            memcpy(m, w, sizeof w);
            m[i] ^= (uint8_t)(1u << bit);
            back = keep;
            if (ws_config_decode(m, sizeof w, &back, &d) == WS_OK) {
                uint8_t again[WS_CONFIG_WIRE_SIZE];
                ++accepted;
                CHECK_EQ(ws_config_validate(&back, NULL), WS_OK);
                CHECK_EQ(ws_config_encode(&back, again), WS_OK);
                CHECK(memcmp(again, m, sizeof again) == 0);
            } else {
                CHECK(memcmp(&back, &keep, sizeof keep) == 0);
            }
        }
    CHECK(accepted > 0 && accepted < WS_CONFIG_WIRE_SIZE * 8);

    /* invalid configurations are not encoded */
    c.http_port = 0;
    CHECK_EQ(ws_config_encode(&c, w), WS_E_PORT);
}

static uint32_t rng = 614;
static uint32_t next_rand(void) { rng = rng * 1103515245u + 12345u; return rng >> 8; }

/* random edits of the sample: never a crash, an accepted text always
 * validates and survives format + parse */
static void test_text_fuzz(void) {
    char text[sizeof sample + 64];
    unsigned ok = 0;
    for (int round = 0; round < 20000; ++round) {
        size_t n = sizeof sample - 1;
        memcpy(text, sample, n);
        const int edits = 1 + (int)(next_rand() % 4);
        for (int k = 0; k < edits; ++k) {
            const size_t at = next_rand() % n;
            static const char pool[] = "0123456789=#. ,\n\r\t/aZ_-\x01\x80";
            switch (next_rand() % 3) {
            case 0: text[at] = pool[next_rand() % (sizeof pool - 1)]; break;
            case 1: memmove(text + at, text + at + 1, n - at - 1); --n; break;
            default:
                if (n + 1 < sizeof text) { memmove(text + at + 1, text + at, n - at); text[at] = pool[next_rand() % (sizeof pool - 1)]; ++n; }
            }
        }
        ws_config c, back;
        ws_config_defaults(&c);
        ws_diag d;
        if (ws_config_parse(text, n, &c, &d) == WS_OK) {
            char out[WS_CONFIG_TEXT_MAX];
            ++ok;
            CHECK_EQ(ws_config_validate(&c, NULL), WS_OK);
            CHECK(ws_config_format(&c, out, sizeof out) > 0);
            CHECK_EQ(parse(out, &back, &d), WS_OK);
            CHECK(memcmp(&back, &c, sizeof c) == 0);
        } else {
            CHECK(d.code < 0);
        }
    }
    CHECK(ok > 100);
}

/* ---- fake platform ---- */

enum { KIND_FREE, KIND_ROOT, KIND_CRED, KIND_LISTEN };

typedef struct fake {
    uint8_t kind[64];
    uint16_t port[64];
    uint32_t addr[64];
    int open;                   /* handles held now */
    int listens, closes;
    uint16_t busy_port;         /* listen on it fails */
    int root_fails, cred_fails, close_fails, bad_handle;
    char last_root[160], last_cred[40];
    uint64_t now;
    int stop;
    int events;
} fake;

static int32_t fake_new(fake* f, uint8_t kind, ws_handle* out) {
    for (int i = 0; i < 64; ++i)
        if (f->kind[i] == KIND_FREE) { f->kind[i] = kind; ++f->open; *out = i; return WS_OK; }
    return WS_E_FULL;
}

static int32_t fake_close_kind(fake* f, ws_handle h, uint8_t kind) {
    ++f->closes;
    if (h < 0 || h >= 64 || f->kind[h] != kind) return WS_E_INVALID;
    f->kind[h] = KIND_FREE;
    --f->open;
    return f->close_fails ? WS_E_ADAPTER : WS_OK;
}

static int32_t f_listen(void* ctx, uint32_t addr, uint16_t port, uint32_t backlog, ws_handle* out) {
    fake* f = ctx;
    (void)backlog;
    ++f->listens;
    if (port == f->busy_port) return WS_E_PORT;
    if (f->bad_handle) { *out = -5; return WS_OK; }
    int32_t r = fake_new(f, KIND_LISTEN, out);
    if (!r) { f->port[*out] = port; f->addr[*out] = addr; }
    return r;
}
static int32_t f_accept(void* ctx, ws_handle l, ws_handle* out, uint32_t* a, uint16_t* p) {
    (void)ctx; (void)l; (void)out; (void)a; (void)p; return WS_E_AGAIN;
}
static int32_t f_recv(void* ctx, ws_handle c, void* b, uint32_t n, uint32_t* got) {
    (void)ctx; (void)c; (void)b; (void)n; *got = 0; return WS_E_AGAIN;
}
static int32_t f_send(void* ctx, ws_handle c, const void* b, uint32_t n, uint32_t* sent) {
    (void)ctx; (void)c; (void)b; (void)n; *sent = 0; return WS_E_AGAIN;
}
static int32_t f_net_close(void* ctx, ws_handle h) { return fake_close_kind(ctx, h, KIND_LISTEN); }
static int32_t f_open_root(void* ctx, const char* path, uint32_t len, ws_handle* out) {
    fake* f = ctx;
    memcpy(f->last_root, path, len);
    f->last_root[len] = 0;
    if (f->root_fails) return WS_E_ROOT;
    return fake_new(f, KIND_ROOT, out);
}
static int32_t f_open(void* ctx, ws_handle r, const char* p, uint32_t n, ws_handle* out) {
    (void)ctx; (void)r; (void)p; (void)n; (void)out; return WS_E_INVALID;
}
static int32_t f_size(void* ctx, ws_handle h, uint64_t* out) { (void)ctx; (void)h; *out = 0; return WS_E_INVALID; }
static int32_t f_read(void* ctx, ws_handle h, uint64_t o, void* b, uint32_t n, uint32_t* got) {
    (void)ctx; (void)h; (void)o; (void)b; (void)n; *got = 0; return WS_E_INVALID;
}
static int32_t f_fs_close(void* ctx, ws_handle h) { return fake_close_kind(ctx, h, KIND_ROOT); }
static uint64_t f_mono(void* ctx) { return ((fake*)ctx)->now; }
static int32_t f_utc(void* ctx, int64_t* out) { (void)ctx; *out = 1798761600; return WS_OK; }
static int32_t f_fill(void* ctx, void* b, uint32_t n) { (void)ctx; memset(b, 0xA5, n); return WS_OK; }
static int32_t f_cred(void* ctx, const char* name, uint32_t len, ws_handle* out) {
    fake* f = ctx;
    memcpy(f->last_cred, name, len);
    f->last_cred[len] = 0;
    if (f->cred_fails) return WS_E_TLS;
    return fake_new(f, KIND_CRED, out);
}
static int32_t f_cred_close(void* ctx, ws_handle h) { return fake_close_kind(ctx, h, KIND_CRED); }
static void f_event(void* ctx, uint8_t level, int32_t code, const char* msg) {
    (void)level; (void)code;
    ++((fake*)ctx)->events;
    CHECK(msg && strlen(msg) < 64);
}
static int f_stop(void* ctx) { return ((fake*)ctx)->stop; }

static const ws_net_ops net_ops = { f_listen, f_accept, f_recv, f_send, f_net_close };
static const ws_fs_ops fs_ops = { f_open_root, f_open, f_size, f_read, f_fs_close };
static const ws_clock_ops clock_ops = { f_mono, f_utc };
static const ws_entropy_ops entropy_ops = { f_fill };
static const ws_tls_ops tls_ops = { f_cred, f_cred_close };
static const ws_log_ops log_ops = { f_event };

static uint8_t arena[WS_MEMORY_BUDGET];

static ws_platform platform_for(fake* f, int with_tls) {
    ws_platform p = { WS_PLATFORM_ABI, f, &net_ops, &fs_ops, &clock_ops, &entropy_ops,
                      with_tls ? &tls_ops : NULL, &log_ops, f_stop, arena, sizeof arena };
    return p;
}

static const ws_handler_info static_handler = { WS_HANDLER_API, "static" };

static void engine_ready(ws_engine* e, fake* f, int with_tls) {
    memset(f, 0, sizeof *f);
    ws_platform p = platform_for(f, with_tls);
    CHECK_EQ(ws_engine_init(e, &p), WS_OK);
    CHECK_EQ(ws_engine_register_handler(e, &static_handler), WS_OK);
}

static void test_engine_init(void) {
    ws_engine e;
    fake f;
    memset(&f, 0, sizeof f);
    ws_platform p = platform_for(&f, 1);
    p.abi = 2;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_VERSION);
    p = platform_for(&f, 1);
    ws_net_ops partial = net_ops;
    partial.accept = NULL;
    p.net = &partial;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_ADAPTER);
    p = platform_for(&f, 1);
    p.entropy = NULL;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_ADAPTER);
    p = platform_for(&f, 1);
    ws_tls_ops half = { f_cred, NULL };
    p.tls = &half;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_ADAPTER);
    p = platform_for(&f, 1);
    p.arena = NULL;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_INVALID);
    CHECK_EQ(ws_engine_init(NULL, &p), WS_E_INVALID);

    /* a fresh engine: STOPPED, defaults, nothing opened, nothing listening */
    engine_ready(&e, &f, 1);
    CHECK_EQ(e.state, WS_STATE_STOPPED);
    CHECK_EQ(f.listens, 0);
    CHECK_EQ(f.open, 0);
    ws_status s;
    ws_engine_status(&e, &s);
    CHECK_EQ(s.state, WS_STATE_STOPPED);
    CHECK_EQ(s.http_listening + s.https_listening, 0);
    CHECK_EQ(s.listen_addr, WS_LOOPBACK_ADDR);
    CHECK_EQ(ws_engine_poll(&e), WS_STATE_STOPPED);
    CHECK_EQ(f.listens, 0);
    /* default configuration enables nothing: start refuses */
    CHECK_EQ(ws_engine_start(&e), WS_E_NOTHING);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(ws_engine_stop(&e), WS_OK);
}

static void test_handlers(void) {
    ws_engine e;
    fake f;
    engine_ready(&e, &f, 0);
    ws_handler_info h = { WS_HANDLER_API + 1, "future" };
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_VERSION);
    CHECK_EQ(ws_engine_register_handler(&e, &static_handler), WS_E_DUPLICATE);
    ws_handler_info bad = { WS_HANDLER_API, "Bad.so" };
    CHECK_EQ(ws_engine_register_handler(&e, &bad), WS_E_HANDLER);
    ws_handler_info empty = { WS_HANDLER_API, "" };
    CHECK_EQ(ws_engine_register_handler(&e, &empty), WS_E_HANDLER);
    ws_handler_info unterminated = { WS_HANDLER_API, { 0 } };
    memset(unterminated.id, 'a', sizeof unterminated.id);
    CHECK_EQ(ws_engine_register_handler(&e, &unterminated), WS_E_HANDLER);
    for (int i = 1; i < WS_HANDLERS_MAX; ++i) {
        ws_handler_info x = { WS_HANDLER_API, "" };
        snprintf(x.id, sizeof x.id, "mod-%d", i);
        CHECK_EQ(ws_engine_register_handler(&e, &x), WS_OK);
    }
    ws_handler_info more = { WS_HANDLER_API, "one-more" };
    CHECK_EQ(ws_engine_register_handler(&e, &more), WS_E_FULL);

    /* a configuration naming an unregistered handler is refused as a whole */
    ws_config c, before = e.config;
    const uint32_t gen = e.generation;
    ws_diag d;
    CHECK_EQ(parse("format = kos-webserver 1\nroot = /srv/a\nhttp = on\nhandlers = static,php\n", &c, &d), WS_OK);
    CHECK_EQ(ws_engine_set_config(&e, &c, &d), WS_E_HANDLER);
    CHECK_EQ(d.field, WS_F_HANDLERS);
    CHECK(memcmp(&e.config, &before, sizeof before) == 0);
    CHECK_EQ(e.generation, gen);
    strcpy(c.handlers[1], "mod-3");
    CHECK_EQ(ws_engine_set_config(&e, &c, &d), WS_OK);
    CHECK_EQ(e.generation, gen + 1);
}

static void load(ws_engine* e, const char* text) {
    ws_diag d;
    int32_t r = ws_engine_load_text(e, text, strlen(text), &d);
    if (r) { printf("FAIL load: %d field %u line %u\n", r, d.field, d.line); ++failures; }
    ++checks;
}

static void test_start_stop(void) {
    ws_engine e;
    fake f;
    engine_ready(&e, &f, 0);
    load(&e, "format = kos-webserver 1\nroot = /home/users/1000/www\nhttp = on\n");
    CHECK_EQ(f.listens, 0);                 /* configuring never listens */
    f.now = 1000;
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    CHECK_EQ(e.state, WS_STATE_RUNNING);
    CHECK(strcmp(f.last_root, "/home/users/1000/www") == 0);
    CHECK_EQ(f.listens, 1);
    CHECK_EQ(f.open, 2);                    /* root + HTTP listener */
    CHECK_EQ(f.port[e.http_listener], 8080);
    CHECK_EQ(f.addr[e.http_listener], WS_LOOPBACK_ADDR);
    CHECK_EQ(ws_engine_start(&e), WS_E_STATE);

    /* running: configuration and handlers are frozen (reload is #621) */
    ws_config c = e.config;
    c.http_port = 9090;
    ws_diag d;
    CHECK_EQ(ws_engine_set_config(&e, &c, &d), WS_E_STATE);
    CHECK_EQ(e.config.http_port, 8080);
    CHECK_EQ(ws_engine_load_text(&e, "format = kos-webserver 1\n", 25, &d), WS_E_STATE);
    ws_handler_info h = { WS_HANDLER_API, "late" };
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_STATE);

    f.now = 3500;
    ws_status s;
    ws_engine_status(&e, &s);
    CHECK_EQ(s.state, WS_STATE_RUNNING);
    CHECK_EQ(s.http_listening, 1);
    CHECK_EQ(s.https_listening, 0);
    CHECK_EQ(s.uptime_ms, 2500);
    CHECK_EQ(s.starts, 1);

    uint8_t w[WS_STATUS_WIRE_SIZE];
    ws_status back;
    ws_status_encode(&s, w);
    CHECK(memcmp(w, "KWSS\x01\x00\x38\x00", 8) == 0);
    CHECK_EQ(ws_status_decode(w, sizeof w, &back), WS_OK);
    CHECK(memcmp(&back, &s, sizeof s) == 0);
    w[13] = 1;
    CHECK_EQ(ws_status_decode(w, sizeof w, &back), WS_E_FORMAT);
    w[13] = 0; w[8] = 7;
    CHECK_EQ(ws_status_decode(w, sizeof w, &back), WS_E_FORMAT);
    w[8] = 1; w[4] = 2;
    CHECK_EQ(ws_status_decode(w, sizeof w, &back), WS_E_VERSION);
    CHECK_EQ(ws_status_decode(w, sizeof w - 1, &back), WS_E_VERSION);

    CHECK_EQ(ws_engine_stop(&e), WS_OK);
    CHECK_EQ(e.state, WS_STATE_STOPPED);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(ws_engine_stop(&e), WS_OK);    /* idempotent */
    CHECK_EQ(f.closes, 2);
    ws_engine_status(&e, &s);
    CHECK_EQ(s.http_listening, 0);
    CHECK_EQ(s.stops, 1);
    CHECK_EQ(s.uptime_ms, 0);

    /* start again after stop */
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    CHECK_EQ(f.open, 2);
    f.stop = 1;                             /* the process was asked to stop */
    CHECK_EQ(ws_engine_poll(&e), WS_STATE_STOPPED);
    CHECK_EQ(f.open, 0);
    CHECK(f.events >= 4);
}

static void test_https_and_rollback(void) {
    ws_engine e;
    fake f;
    static const char both[] =
        "format = kos-webserver 1\nroot = /srv/site\nhttp = on\nhttps = on\ncertificate = site\n";

    /* HTTPS with no TLS adapter: refused, nothing opened, no HTTP alone */
    engine_ready(&e, &f, 0);
    load(&e, both);
    CHECK_EQ(ws_engine_start(&e), WS_E_TLS);
    CHECK_EQ(f.listens, 0);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(e.last_error, WS_E_TLS);

    /* both sides with TLS */
    engine_ready(&e, &f, 1);
    load(&e, both);
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    CHECK_EQ(f.open, 4);
    CHECK(strcmp(f.last_cred, "site") == 0);
    CHECK_EQ(f.port[e.https_listener], 8443);
    CHECK_EQ(ws_engine_stop(&e), WS_OK);
    CHECK_EQ(f.open, 0);

    /* HTTPS port taken: the HTTP listener, credentials and root are closed */
    engine_ready(&e, &f, 1);
    load(&e, both);
    f.busy_port = 8443;
    CHECK_EQ(ws_engine_start(&e), WS_E_PORT);
    CHECK_EQ(e.state, WS_STATE_STOPPED);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(e.last_field, WS_F_HTTPS_PORT);
    CHECK_EQ(e.failed_starts, 1);
    CHECK_EQ(e.http_listener, WS_NO_HANDLE);
    f.busy_port = 0;
    CHECK_EQ(ws_engine_start(&e), WS_OK);   /* and it can start once the port is free */
    CHECK_EQ(e.last_error, WS_OK);
    ws_engine_stop(&e);

    /* credentials missing from the store */
    f.cred_fails = 1;
    CHECK_EQ(ws_engine_start(&e), WS_E_TLS);
    CHECK_EQ(e.last_field, WS_F_CERTIFICATE);
    CHECK_EQ(f.open, 0);
    f.cred_fails = 0;

    /* root cannot be opened */
    f.root_fails = 1;
    const int listens_before = f.listens;
    CHECK_EQ(ws_engine_start(&e), WS_E_ROOT);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(f.listens, listens_before);    /* no listen attempted after the root failed */
    f.root_fails = 0;

    /* an adapter that says OK without a handle is not trusted */
    f.bad_handle = 1;
    CHECK_EQ(ws_engine_start(&e), WS_E_ADAPTER);
    CHECK_EQ(f.open, 0);
    f.bad_handle = 0;

    /* arena too small for the configured connections */
    engine_ready(&e, &f, 1);
    e.platform.arena_size = 1024;
    load(&e, both);
    CHECK_EQ(ws_engine_start(&e), WS_E_MEMORY);
    CHECK_EQ(f.open, 0);

    /* a close that fails still leaves nothing held and the state STOPPED */
    engine_ready(&e, &f, 1);
    load(&e, both);
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    f.close_fails = 1;
    CHECK_EQ(ws_engine_stop(&e), WS_E_ADAPTER);
    CHECK_EQ(e.state, WS_STATE_STOPPED);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(e.root, WS_NO_HANDLE);
    CHECK_EQ(e.credentials, WS_NO_HANDLE);

    /* exposure reaches the listener exactly as configured */
    engine_ready(&e, &f, 0);
    load(&e, "format = kos-webserver 1\nroot = /srv/site\nhttp = on\nlisten = 0.0.0.0\nexpose = all\n");
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    CHECK_EQ(f.addr[e.http_listener], 0);
    ws_engine_stop(&e);

    /* the arena is cleared on start and on stop */
    memset(arena, 0x5A, sizeof arena);
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    CHECK_EQ(arena[0], 0);
    memset(arena, 0x5A, ws_config_memory(&e.config));
    ws_engine_stop(&e);
    CHECK_EQ(arena[ws_config_memory(&e.config) - 1], 0);
}

static void test_names(void) {
    CHECK(strcmp(ws_result_name(WS_OK), "ok") == 0);
    CHECK(strcmp(ws_result_name(WS_E_AGAIN), "again") == 0);
    CHECK(strcmp(ws_result_name(-999), "unknown") == 0);
    CHECK(strcmp(ws_result_name(5), "unknown") == 0);
    CHECK(strcmp(ws_field_name(WS_F_ROOT), "root") == 0);
    CHECK(strcmp(ws_field_name(WS_F_HANDLERS), "handlers") == 0);
    CHECK(strcmp(ws_field_name(WS_F_COUNT), "-") == 0);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    test_defaults();
    test_parse_sample();
    test_rejections();
    test_roots();
    test_format_header();
    test_wire();
    test_text_fuzz();
    test_engine_init();
    test_handlers();
    test_start_stop();
    test_https_and_rollback();
    test_names();
    if (failures) {
        printf("webserver engine tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("webserver engine tests: %d checks passed (%u-bit host)\n", checks, (unsigned)(sizeof(void*) * 8));
    return 0;
}
