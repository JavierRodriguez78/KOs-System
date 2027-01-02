/* Host tests for the web server configuration and engine (#614):
 * kernel/user/webserver/ws_config.c and ws_engine.c with fake adapters.
 * Build: cc -std=c11 -I kernel/user/webserver this file + both sources. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ws_config.h"
#include "ws_engine.h"
#include "ws_exchange.h"
#include "ws_router.h"
#include "ws_static.h"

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
    static const uint8_t head[] = { 'K', 'W', 'S', 'C', 1, 0, 0x24, 0x05 };
    CHECK(memcmp(w, head, sizeof head) == 0);
    CHECK_EQ(w[8], 0);                                       /* empty root */
    static const uint8_t addr[] = { 1, 0, 0, 0x7F, 0, 0, 0, 0, 0x90, 0x1F, 0xFB, 0x20, 0x04, 0x03 };
    CHECK(memcmp(w + 136, addr, sizeof addr) == 0);          /* 127.0.0.1, flags, 8080, 8443, TLS 1.3 */
    static const uint8_t lim[] = { 4, 0, 0, 0, 0, 0x10, 0, 0, 0, 4, 0, 0, 0, 0x10, 0, 0,
                                   32, 0, 0, 0, 0x10, 0x27, 0, 0, 0x30, 0x75, 0, 0, 0, 0, 0x40, 0 };
    CHECK(memcmp(w + 182, lim, sizeof lim) == 0);
    CHECK_EQ(w[214], 1);
    CHECK(memcmp(w + 215, "static\0\0\0\0\0\0\0\0\0\0", 16) == 0);
    for (size_t i = 231; i < 343; ++i) CHECK_EQ(w[i], 0);
    CHECK_EQ(w[343], 1);                                     /* one route */
    CHECK(memcmp(w + 344, "/", 2) == 0);                     /* "/" */
    CHECK(memcmp(w + 344 + 64, "static", 7) == 0);
    CHECK_EQ(w[344 + 80], 3);
    CHECK(memcmp(w + 344 + 81, ".html\0\0\0\0\0.htm\0\0\0\0\0\0.css", 24) == 0);
    for (size_t i = 344 + 121; i < WS_CONFIG_WIRE_SIZE; ++i) CHECK_EQ(w[i], 0);
    unsigned sum = 0;
    for (size_t i = 0; i < sizeof w; ++i) sum = sum * 31u + w[i];
    CHECK_EQ(sum, 0x9F6D6048u);                              /* golden: same on i386 and x86-64 */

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
        { 1312, 1, WS_E_FORMAT },                             /* reserved */
        { 1315, 1, WS_E_FORMAT },                             /* reserved */
        { 343, 9, WS_E_HANDLER },                             /* too many routes */
        { 344 + 121 * 3, '/', WS_E_FORMAT },                  /* junk in an unused route */
        { 344 + 80, 5, WS_E_INVALID },                        /* five extensions */
        { 344 + 81 + 10 * 3, '.', WS_E_FORMAT },              /* junk in an unused extension */
        { 344 + 82, 'H', WS_E_INVALID },                      /* ".Html": uppercase */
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

enum { KIND_FREE, KIND_ROOT, KIND_CRED, KIND_LISTEN, KIND_FILE };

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
    const char* file_name[8];   /* files below the root, relative ("a/b.html") */
    const char* file_data[8];
    uint64_t file_size[8];      /* what size() reports; 0: strlen(data) */
    uint8_t file_of[64];        /* handle -> file index */
    int opened_files;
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
    fake* f = ctx;
    if (r < 0 || r >= 64 || f->kind[r] != KIND_ROOT) return WS_E_INVALID;
    for (int i = 0; i < 8 && f->file_name[i]; ++i)
        if (strlen(f->file_name[i]) == n && memcmp(f->file_name[i], p, n) == 0) {
            int32_t res = fake_new(f, KIND_FILE, out);
            if (!res) { f->file_of[*out] = (uint8_t)i; ++f->opened_files; }
            return res;
        }
    return WS_E_NOT_FOUND;
}
static int32_t f_size(void* ctx, ws_handle h, uint64_t* out) {
    fake* f = ctx;
    if (h < 0 || h >= 64 || f->kind[h] != KIND_FILE) return WS_E_INVALID;
    const int i = f->file_of[h];
    *out = f->file_size[i] ? f->file_size[i] : strlen(f->file_data[i]);
    return WS_OK;
}
static int32_t f_read(void* ctx, ws_handle h, uint64_t o, void* b, uint32_t n, uint32_t* got) {
    fake* f = ctx;
    *got = 0;
    if (h < 0 || h >= 64 || f->kind[h] != KIND_FILE) return WS_E_INVALID;
    const char* data = f->file_data[f->file_of[h]];
    const uint64_t len = strlen(data);
    if (o >= len) return WS_OK;
    const uint32_t k = (uint32_t)(len - o < n ? len - o : n);
    memcpy(b, data + o, k);
    *got = k;
    return WS_OK;
}
static int32_t f_fs_close(void* ctx, ws_handle h) {
    fake* f = ctx;
    return fake_close_kind(ctx, h, (h >= 0 && h < 64 && f->kind[h] == KIND_FILE) ? KIND_FILE : KIND_ROOT);
}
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
/* Sessions: the engine itself only checks they are all there (ws_server
 * drives them, kernel/tests/webserver/test_ws_server.c) */
static int32_t f_sess_open(void* ctx, ws_handle c, ws_handle s, ws_handle* out) {
    (void)ctx; (void)c; (void)s; *out = 0; return WS_OK;
}
static int32_t f_sess(void* ctx, ws_handle s) { (void)ctx; (void)s; return WS_OK; }
static int32_t f_sess_recv(void* ctx, ws_handle s, void* b, uint32_t cap, uint32_t* got) {
    (void)ctx; (void)s; (void)b; (void)cap; *got = 0; return WS_OK;
}
static int32_t f_sess_send(void* ctx, ws_handle s, const void* b, uint32_t len, uint32_t* sent) {
    (void)ctx; (void)s; (void)b; *sent = len; return WS_OK;
}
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
static const ws_tls_ops tls_ops = { f_cred, f_cred_close, f_sess_open, f_sess, f_sess_recv, f_sess_send, f_sess, f_sess };
static const ws_log_ops log_ops = { f_event };

static uint8_t arena[WS_MEMORY_BUDGET];

static ws_platform platform_for(fake* f, int with_tls) {
    ws_platform p = { WS_PLATFORM_ABI, f, &net_ops, &fs_ops, &clock_ops, &entropy_ops,
                      with_tls ? &tls_ops : NULL, &log_ops, f_stop, arena, sizeof arena };
    return p;
}

static ws_static_state static_state;
static ws_handler static_handler;

static void engine_ready(ws_engine* e, fake* f, int with_tls) {
    memset(f, 0, sizeof *f);
    memset(&static_state, 0, sizeof static_state);
    ws_static_handler(&static_handler, &static_state);
    ws_platform p = platform_for(f, with_tls);
    CHECK_EQ(ws_engine_init(e, &p), WS_OK);
    CHECK_EQ(ws_engine_register_handler(e, &static_handler), WS_OK);
}

/* ---- a simulated dynamic handler: generated text, behaviour on demand ---- */

enum sim_mode { SIM_OK, SIM_OPEN_FAILS, SIM_BAD_TYPE, SIM_BAD_FLAGS, SIM_TOO_BIG, SIM_OVERFLOW,
                SIM_SHORT, SIM_AGAIN_FIRST, SIM_READ_FAILS, SIM_NO_JOB, SIM_HUGE_GOT, SIM_STALL };

typedef struct sim {
    int mode;
    int32_t open_error;
    int open_jobs, opens, cancels, closes, reads;
    int saw_fs;                 /* env->fs was given: must never happen */
    char body[128];
    uint32_t pos;
    int again_done;
} sim;

static int32_t sim_open(void* ctx, const ws_handler_env* env, const ws_route_match* m,
                        const ws_request* req, ws_handle* job, ws_response_head* head) {
    sim* s = ctx;
    ++s->opens;
    if (env->fs || env->root != WS_NO_HANDLE) s->saw_fs = 1;
    if (s->mode == SIM_OPEN_FAILS) return s->open_error;
    snprintf(s->body, sizeof s->body, "sim %s q=%u", m->target + m->rel_offset, req->param_count);
    s->pos = 0;
    s->again_done = 0;
    memset(head, 0, sizeof *head);
    head->content_type = s->mode == SIM_BAD_TYPE ? 9 : WS_CT_TEXT;
    head->flags = s->mode == SIM_BAD_FLAGS ? 1 : 0;
    head->content_length = s->mode == SIM_TOO_BIG ? (uint64_t)1 << 40 : strlen(s->body);
    if (s->mode == SIM_OVERFLOW) head->content_length -= 3;
    if (s->mode == SIM_SHORT) head->content_length += 3;
    ++s->open_jobs;
    *job = s->mode == SIM_NO_JOB ? -1 : 7;
    return WS_OK;
}
static int32_t sim_read(void* ctx, const ws_handler_env* env, ws_handle job, void* buf, uint32_t cap, uint32_t* got) {
    sim* s = ctx;
    (void)env;
    ++s->reads;
    *got = 0;
    CHECK_EQ(job, 7);
    if (s->mode == SIM_AGAIN_FIRST && !s->again_done) { s->again_done = 1; return WS_E_AGAIN; }
    if (s->mode == SIM_STALL && s->pos > 0) return WS_E_AGAIN;
    if (s->mode == SIM_STALL) { memcpy(buf, s->body, 1); s->pos = 1; *got = 1; return WS_OK; }
    if (s->mode == SIM_READ_FAILS && s->pos > 0) return WS_E_ADAPTER;
    const uint32_t len = (uint32_t)strlen(s->body);
    uint32_t k = len - s->pos < cap ? len - s->pos : cap;
    if (s->mode == SIM_READ_FAILS && k > 2) k = 2;
    if (s->mode == SIM_HUGE_GOT) { *got = cap + 1; return WS_OK; }
    memcpy(buf, s->body + s->pos, k);
    s->pos += k;
    *got = k;
    return WS_OK;
}
static void sim_cancel(void* ctx, const ws_handler_env* env, ws_handle job) { (void)env; (void)job; ++((sim*)ctx)->cancels; }
static void sim_close(void* ctx, const ws_handler_env* env, ws_handle job) {
    sim* s = ctx;
    (void)env; (void)job;
    ++s->closes;
    --s->open_jobs;
}
static const ws_handler_ops sim_ops = { sim_open, sim_read, sim_cancel, sim_close };

/* a handler descriptor with the sim operations; exts like ".php,.sim" */
static ws_handler mk(const char* id, uint8_t kind, const char* exts, sim* s) {
    ws_handler h;
    memset(&h, 0, sizeof h);
    h.api = WS_HANDLER_API;
    h.kind = kind;
    snprintf(h.id, sizeof h.id, "%s", id);
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", exts);
    for (char* t = strtok(tmp, ","); t && h.ext_count < WS_HANDLER_EXTS; t = strtok(NULL, ","))
        snprintf(h.ext[h.ext_count++], WS_EXT_MAX + 1, "%s", t);
    h.ops = &sim_ops;
    h.ctx = s;
    return h;
}

static void test_engine_init(void) {
    ws_engine e;
    fake f;
    memset(&f, 0, sizeof f);
    ws_platform p = platform_for(&f, 1);
    p.abi = WS_PLATFORM_ABI - 1u;          /* a platform of the old table (before #619) */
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
    ws_tls_ops half = { f_cred, NULL, f_sess_open, f_sess, f_sess_recv, f_sess_send, f_sess, f_sess };
    p.tls = &half;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_ADAPTER);
    ws_tls_ops no_session = tls_ops;         /* #619: every session operation too */
    no_session.shutdown = NULL;
    p.tls = &no_session;
    CHECK_EQ(ws_engine_init(&e, &p), WS_E_ADAPTER);
    p = platform_for(&f, 1);
    CHECK_EQ(ws_engine_init(&e, &p), WS_OK);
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
    sim s;
    memset(&s, 0, sizeof s);
    ws_handler h = mk("future", WS_HANDLER_DYNAMIC, ".sim", &s);
    h.api = WS_HANDLER_API + 1;
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_VERSION);
    CHECK_EQ(ws_engine_register_handler(&e, &static_handler), WS_E_DUPLICATE);
    h = mk("Bad.so", WS_HANDLER_DYNAMIC, ".sim", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("", WS_HANDLER_DYNAMIC, ".sim", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("x", WS_HANDLER_DYNAMIC, ".sim", &s);
    memset(h.id, 'a', sizeof h.id);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("nokind", 0, ".sim", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("noext", WS_HANDLER_DYNAMIC, ".sim", &s);
    h.ext_count = 0;
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("badext", WS_HANDLER_DYNAMIC, ".SIM", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("dupext", WS_HANDLER_DYNAMIC, ".sim,.sim", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("noops", WS_HANDLER_DYNAMIC, ".sim", &s);
    h.ops = NULL;
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    ws_handler_ops half = sim_ops;
    half.cancel = NULL;
    h = mk("halfops", WS_HANDLER_DYNAMIC, ".sim", &s);
    h.ops = &half;
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    /* a static handler would send source as text: refused for code types */
    h = mk("leaky", WS_HANDLER_STATIC, ".html,.php", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    h = mk("leaky2", WS_HANDLER_STATIC, ".phtml", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_HANDLER);
    for (int i = 1; i < WS_HANDLERS_MAX; ++i) {
        char id[16];
        snprintf(id, sizeof id, "mod-%d", i);
        h = mk(id, WS_HANDLER_DYNAMIC, ".php,.sim", &s);
        CHECK_EQ(ws_engine_register_handler(&e, &h), WS_OK);
    }
    h = mk("one-more", WS_HANDLER_DYNAMIC, ".sim", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_E_FULL);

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
    sim late;
    memset(&late, 0, sizeof late);
    ws_handler h = mk("late", WS_HANDLER_DYNAMIC, ".sim", &late);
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

    /* certificate reload (#620): a new handle on success, the old one kept on failure */
    engine_ready(&e, &f, 1);
    load(&e, both);
    CHECK_EQ(ws_engine_reload_credentials(&e), WS_E_STATE);      /* not running */
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    const ws_handle first_cred = e.credentials;
    f.cred_fails = 1;
    CHECK_EQ(ws_engine_reload_credentials(&e), WS_E_TLS);
    CHECK_EQ(e.credentials, first_cred);
    CHECK_EQ(f.open, 4);
    CHECK_EQ(e.state, WS_STATE_RUNNING);
    f.cred_fails = 0;
    CHECK_EQ(ws_engine_reload_credentials(&e), WS_OK);
    CHECK(e.credentials != first_cred && e.credentials != WS_NO_HANDLE);
    CHECK_EQ(f.open, 4);                                         /* the old handle closed */
    CHECK_EQ(ws_engine_stop(&e), WS_OK);
    CHECK_EQ(f.open, 0);
    CHECK_EQ(ws_engine_reload_credentials(NULL), WS_E_INVALID);
    load(&e, "format = kos-webserver 1\nroot = /srv/site\nhttp = on\n");
    CHECK_EQ(ws_engine_start(&e), WS_OK);
    CHECK_EQ(ws_engine_reload_credentials(&e), WS_E_STATE);      /* no HTTPS */
    ws_engine_stop(&e);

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

/* ---- #628: routes, router, requests, exchanges, handlers ---- */

static void test_route_config(void) {
    ws_config c;
    ws_config_defaults(&c);
    CHECK_EQ(c.route_count, 1);
    CHECK(strcmp(c.routes[0].prefix, "/") == 0);
    CHECK(strcmp(c.routes[0].handler, "static") == 0);
    CHECK_EQ(c.routes[0].ext_count, 3);

    static const char text[] =
        "format = kos-webserver 1\n"
        "handlers = static,sim\n"
        "route = / static .html,.htm,.css\n"
        "route = /app   sim   .php,.sim\n"
        "route = /app/docs static .html\n";
    ws_diag d;
    CHECK_EQ(parse(text, &c, &d), WS_OK);
    CHECK_EQ(c.route_count, 3);
    CHECK(strcmp(c.routes[1].prefix, "/app") == 0);
    CHECK(strcmp(c.routes[1].handler, "sim") == 0);
    CHECK(strcmp(c.routes[1].ext[1], ".sim") == 0);
    char out[WS_CONFIG_TEXT_MAX];
    CHECK(ws_config_format(&c, out, sizeof out) > 0);
    CHECK(strstr(out, "route = /app sim .php,.sim\n") != NULL);
    ws_config back;
    CHECK_EQ(parse(out, &back, &d), WS_OK);
    CHECK(memcmp(&back, &c, sizeof c) == 0);
    uint8_t w[WS_CONFIG_WIRE_SIZE];
    CHECK_EQ(ws_config_encode(&c, w), WS_OK);
    CHECK_EQ(ws_config_decode(w, sizeof w, &back, &d), WS_OK);
    CHECK(memcmp(&back, &c, sizeof c) == 0);

    /* a route list replaces the default route entirely */
    CHECK_EQ(parse("format = kos-webserver 1\nroute = /site static .css\n", &c, &d), WS_OK);
    CHECK_EQ(c.route_count, 1);
    CHECK(strcmp(c.routes[0].prefix, "/site") == 0);

    static const line_case bad[] = {
        { "route = app static .html", WS_E_INVALID, WS_F_ROUTE },
        { "route = /app/ static .html", WS_E_INVALID, WS_F_ROUTE },
        { "route = //app static .html", WS_E_INVALID, WS_F_ROUTE },
        { "route = /.git static .html", WS_E_INVALID, WS_F_ROUTE },
        { "route = /a%2f static .html", WS_E_INVALID, WS_F_ROUTE },
        { "route = / php .php", WS_E_HANDLER, WS_F_ROUTE },           /* handler not enabled */
        { "route = / static .PHP", WS_E_INVALID, WS_F_ROUTE },
        { "route = / static html", WS_E_INVALID, WS_F_ROUTE },
        { "route = / static .a-b", WS_E_INVALID, WS_F_ROUTE },
        { "route = / static .abcdefghi", WS_E_INVALID, WS_F_ROUTE },
        { "route = / static .a,.b,.c,.d,.e", WS_E_INVALID, WS_F_ROUTE },
        { "route = / static .html,.html", WS_E_DUPLICATE, WS_F_ROUTE },
        { "route = / static .html,", WS_E_INVALID, WS_F_ROUTE },
        { "route = / static", WS_E_INVALID, WS_F_ROUTE },
        { "route = /", WS_E_HANDLER, WS_F_ROUTE },
        { "route = / static .html\nroute = / static .htm,.html", WS_E_DUPLICATE, WS_F_ROUTE },
        /* the same folder spelled in another case is the same folder on FAT */
        { "route = /App static .html\nroute = /app static .html", WS_E_DUPLICATE, WS_F_ROUTE },
        { "route = /a static .css\nroute = /b static .css\nroute = /c static .css\nroute = /d static .css\n"
          "route = /e static .css\nroute = /f static .css\nroute = /g static .css\nroute = /h static .css\n"
          "route = /i static .css", WS_E_FULL, WS_F_ROUTE },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        ws_diag dd = parse_line(bad[i].line);
        if (dd.code != bad[i].code || dd.field != bad[i].field) {
            printf("FAIL route \"%s\": code %d field %u, want %d %u\n", bad[i].line, dd.code, dd.field,
                   bad[i].code, bad[i].field);
            ++failures;
        }
        ++checks;
    }
    /* same extension under different prefixes is fine: the longer one wins */
    CHECK_EQ(parse_line("route = / static .html\nroute = /docs static .html").code, WS_OK);

    CHECK(ws_is_code_extension(".php"));
    CHECK(ws_is_code_extension(".PHP"));
    CHECK(ws_is_code_extension(".phtml"));
    CHECK(ws_is_code_extension(".cgi"));
    CHECK(!ws_is_code_extension(".html"));
    CHECK(!ws_is_code_extension(".ph"));
    CHECK(!ws_is_code_extension(".phpx"));
    CHECK(!ws_is_code_extension(NULL));
}

static void test_request(void) {
    ws_request r, keep;
    memset(&keep, 0x33, sizeof keep);
    r = keep;
    CHECK_EQ(ws_request_init(&r, 3, 0, "/", 1, NULL, 0), WS_E_METHOD);
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, "x", 1, NULL, 0), WS_E_INVALID);
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, "", 0, NULL, 0), WS_E_INVALID);
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, "/a\0b", 4, NULL, 0), WS_E_INVALID);
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 2, "/", 1, NULL, 0), WS_E_INVALID);
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, "/", 1, "a b", 3), WS_E_INVALID);
    static char longpath[WS_PATH_MAX + 2];
    memset(longpath, 'a', sizeof longpath);
    longpath[0] = '/';
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, longpath, WS_PATH_MAX + 1, NULL, 0), WS_E_TOO_LONG);
    char many[128] = "";
    for (int i = 0; i < 17; ++i) strcat(many, i ? "&k" : "k");
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, "/", 1, many, strlen(many)), WS_E_TOO_LONG);
    CHECK(memcmp(&r, &keep, sizeof r) == 0);          /* failures left it untouched */
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, longpath, WS_PATH_MAX, NULL, 0), WS_OK);

    const char* q = "a=1&&flag&c=&d=x=y";
    CHECK_EQ(ws_request_init(&r, WS_METHOD_HEAD, 1, "/p.html", 7, q, strlen(q)), WS_OK);
    CHECK_EQ(r.method, WS_METHOD_HEAD);
    CHECK_EQ(r.secure, 1);
    CHECK_EQ(r.has_query, 1);
    CHECK_EQ(r.param_count, 4);
    CHECK(memcmp(r.query + r.params[0].key_offset, "a", r.params[0].key_length) == 0);
    CHECK(memcmp(r.query + r.params[0].value_offset, "1", r.params[0].value_length) == 0);
    CHECK_EQ(r.params[1].key_length, 4);              /* "flag" */
    CHECK_EQ(r.params[1].value_length, 0);
    CHECK_EQ(r.params[2].value_length, 0);            /* "c=" */
    CHECK(memcmp(r.query + r.params[3].value_offset, "x=y", 3) == 0);
    CHECK_EQ(ws_request_init(&r, WS_METHOD_GET, 0, "/", 1, NULL, 0), WS_OK);
    CHECK_EQ(r.has_query, 0);
    CHECK_EQ(r.param_count, 0);
}

static sim sim_state;

/* An engine running with the static handler, a simulated dynamic one and
 * these routes. The core is the same code whatever is registered. */
static void engine_with_sim(ws_engine* e, fake* f, const char* extra_config) {
    engine_ready(e, f, 0);
    memset(&sim_state, 0, sizeof sim_state);
    ws_handler h = mk("sim", WS_HANDLER_DYNAMIC, ".php,.sim", &sim_state);
    CHECK_EQ(ws_engine_register_handler(e, &h), WS_OK);
    char text[1024];
    snprintf(text, sizeof text, "format = kos-webserver 1\nroot = /srv/site\nhttp = on\n%s", extra_config);
    load(e, text);
    f->file_name[0] = "index.html"; f->file_data[0] = "<h1>KOs</h1>\n";
    f->file_name[1] = "css/site.css"; f->file_data[1] = "body { color: #123; }\n";
    f->file_name[2] = "big.html"; f->file_data[2] = "x"; f->file_size[2] = WS_FILE_BYTES_DEF + 1;
    f->file_name[3] = "shrink.html"; f->file_data[3] = "short"; f->file_size[3] = 100;
    f->file_name[4] = "app/index.html"; f->file_data[4] = "<p>app</p>";
    f->file_name[5] = "x.php"; f->file_data[5] = "<?php secret(); ?>";
    CHECK_EQ(ws_engine_start(e), WS_OK);
}

static int32_t route(const ws_engine* e, const char* path, ws_route_match* m) {
    ws_request r;
    int32_t res = ws_request_init(&r, WS_METHOD_GET, 0, path, strlen(path), NULL, 0);
    if (res) return res;
    return ws_route_request(e, &r, m);
}

static void test_router(void) {
    ws_engine e;
    fake f;
    engine_with_sim(&e, &f, "handlers = static,sim\nroute = / static .html,.htm,.css\nroute = /app sim .php,.sim\n");
    ws_route_match m;
    CHECK_EQ(route(&e, "/", &m), WS_OK);
    CHECK(strcmp(m.target, "/index.html") == 0);
    CHECK(strcmp(m.ext, ".html") == 0);
    CHECK(strcmp(e.handlers[m.handler].id, "static") == 0);
    CHECK_EQ(route(&e, "/css/site.css", &m), WS_OK);
    CHECK(strcmp(e.handlers[m.handler].id, "static") == 0);
    CHECK_EQ(route(&e, "/Page.HTML", &m), WS_OK);      /* FAT names: case ignored */
    CHECK(strcmp(m.ext, ".html") == 0);
    CHECK_EQ(route(&e, "/app/run.php", &m), WS_OK);
    CHECK(strcmp(e.handlers[m.handler].id, "sim") == 0);
    CHECK(strcmp(m.target + m.rel_offset, "run.php") == 0);
    CHECK_EQ(route(&e, "/APP/deep/run.sim", &m), WS_OK);
    CHECK(strcmp(e.handlers[m.handler].id, "sim") == 0);
    CHECK(strcmp(m.target + m.rel_offset, "deep/run.sim") == 0);
    CHECK_EQ(route(&e, "/app/", &m), WS_OK);            /* index.html: "/app" does not list it, "/" does */
    CHECK(strcmp(e.handlers[m.handler].id, "static") == 0);
    CHECK(strcmp(m.target, "/app/index.html") == 0);
    /* .php outside the PHP route: refused, never sent as a file */
    CHECK_EQ(route(&e, "/x.php", &m), WS_E_FORBIDDEN);
    CHECK_EQ(route(&e, "/apple/x.php", &m), WS_E_FORBIDDEN);  /* "/app" is not a prefix of "/apple" */
    CHECK_EQ(route(&e, "/x.txt", &m), WS_E_FORBIDDEN);
    static const char* const refused[] = {
        "/../etc/users.html", "/a/../b.html", "/./a.html", "//a.html", "/a//b.html", "/.hidden.html",
        "/a/.git/x.html", "/a\\b.html", "/a%2fb.html", "/a%252e.html", "/c:/x.html", "/x.html.",
        "/x.html ", "/x.php.", "/INDEX~1.HTM", "/noext", "/dir.d/noext", "/x.abcdefghi", "/a\x01.html",
        "/a\x7f.html", "/a*.html", "/a?.html", "/a|b.html", "/a<b.html",
    };
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; ++i) {
        int32_t r = route(&e, refused[i], &m);
        if (r != WS_E_FORBIDDEN) { printf("FAIL path \"%s\": %d\n", refused[i], r); ++failures; }
        ++checks;
    }
    ws_engine_stop(&e);

    /* no route covers the path: 404; covered: served */
    engine_with_sim(&e, &f, "route = /site static .html\n");
    CHECK_EQ(route(&e, "/other.html", &m), WS_E_NOT_FOUND);
    CHECK_EQ(route(&e, "/", &m), WS_E_NOT_FOUND);
    CHECK_EQ(route(&e, "/site/a.html", &m), WS_OK);
    CHECK_EQ(route(&e, "/site/a.css", &m), WS_E_FORBIDDEN);
    ws_engine_stop(&e);

    /* the longer prefix wins for the same extension */
    engine_with_sim(&e, &f, "handlers = static,sim\nroute = / static .html\nroute = /gen sim .sim\nroute = /gen/doc static .html\n");
    CHECK_EQ(route(&e, "/gen/doc/a.html", &m), WS_OK);
    CHECK_EQ(m.route, 2);
    CHECK(strcmp(m.target + m.rel_offset, "a.html") == 0);
    CHECK_EQ(route(&e, "/gen/a.html", &m), WS_OK);
    CHECK_EQ(m.route, 0);
    ws_engine_stop(&e);
}

static void test_route_binding(void) {
    ws_engine e;
    fake f;
    engine_ready(&e, &f, 0);
    ws_diag d;
    /* the default configuration serves HTML and CSS only */
    CHECK_EQ(ws_engine_set_config(&e, &e.config, &d), WS_OK);
    /* a route to an extension its handler did not declare */
    ws_config c;
    CHECK_EQ(parse("format = kos-webserver 1\nroute = / static .html,.txt\n", &c, &d), WS_OK);
    ws_config before = e.config;
    CHECK_EQ(ws_engine_set_config(&e, &c, &d), WS_E_HANDLER);
    CHECK_EQ(d.field, WS_F_ROUTE);
    CHECK(memcmp(&e.config, &before, sizeof before) == 0);
    /* a handler that is enabled and routed but not registered (absent) */
    CHECK_EQ(parse("format = kos-webserver 1\nhandlers = static,php\nroute = / static .html\nroute = /x php .php\n", &c, &d), WS_OK);
    CHECK_EQ(ws_engine_set_config(&e, &c, &d), WS_E_HANDLER);
    CHECK_EQ(d.field, WS_F_HANDLERS);
    /* registering the second handler makes the same configuration valid:
     * nothing in the core changed */
    sim s;
    memset(&s, 0, sizeof s);
    ws_handler h = mk("php", WS_HANDLER_DYNAMIC, ".php", &s);
    CHECK_EQ(ws_engine_register_handler(&e, &h), WS_OK);
    CHECK_EQ(ws_engine_set_config(&e, &c, &d), WS_OK);
    CHECK_EQ(e.route_handler[1], 1);
}

/* drains an exchange into out; returns the last result */
static int32_t drain(ws_engine* e, ws_exchange* x, char* out, size_t cap, uint32_t chunk, size_t* len) {
    *len = 0;
    for (int guard = 0; guard < 10000; ++guard) {
        uint32_t got = 0;
        char buf[64];
        int32_t r = ws_exchange_read(e, x, buf, chunk, &got);
        if (r == WS_E_AGAIN) continue;
        if (r) return r;
        if (got == 0) return WS_OK;
        if (*len + got <= cap) memcpy(out + *len, buf, got);
        *len += got;
    }
    return WS_E_TIMEOUT;
}

static int32_t begin(ws_engine* e, ws_exchange* x, uint8_t method, const char* path, const char* query) {
    ws_request r;
    int32_t res = ws_request_init(&r, method, 0, path, strlen(path), query, query ? strlen(query) : 0);
    if (res) return res;
    return ws_exchange_begin(e, &r, x);
}

static void test_exchange_static(void) {
    ws_engine e;
    fake f;
    engine_with_sim(&e, &f, "");        /* the default routes: HTML and CSS only */
    const int base = f.open;            /* root + listener */
    ws_exchange x;
    char out[256];
    size_t len;

    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/", NULL), WS_OK);
    CHECK_EQ(x.state, WS_X_STREAMING);
    CHECK_EQ(x.head.content_type, WS_CT_HTML);
    CHECK_EQ(x.head.content_length, 13);
    CHECK_EQ(drain(&e, &x, out, sizeof out, 4, &len), WS_OK);
    CHECK_EQ(len, 13);
    CHECK(memcmp(out, "<h1>KOs</h1>\n", 13) == 0);
    CHECK_EQ(x.state, WS_X_DONE);
    CHECK_EQ(f.open, base);             /* the file was closed */
    uint32_t got = 9;
    CHECK_EQ(ws_exchange_read(&e, &x, out, 8, &got), WS_OK);   /* done stays done */
    CHECK_EQ(got, 0);

    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/css/site.css", NULL), WS_OK);
    CHECK_EQ(x.head.content_type, WS_CT_CSS);
    CHECK_EQ(drain(&e, &x, out, sizeof out, 64, &len), WS_OK);
    CHECK_EQ(len, strlen(f.file_data[1]));

    /* HEAD: headers only, no body read, nothing left open */
    const int opened = f.opened_files;
    CHECK_EQ(begin(&e, &x, WS_METHOD_HEAD, "/index.html", NULL), WS_OK);
    CHECK_EQ(x.state, WS_X_DONE);
    CHECK_EQ(x.head.content_length, 13);
    CHECK_EQ(f.opened_files, opened + 1);
    CHECK_EQ(f.open, base);

    /* the default configuration never runs or sends code */
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/x.php", NULL), WS_E_FORBIDDEN);
    CHECK_EQ(ws_http_status(x.result), 403);
    CHECK_EQ(sim_state.opens, 0);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/readme.txt", NULL), WS_E_FORBIDDEN);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/missing.html", NULL), WS_E_NOT_FOUND);
    CHECK_EQ(ws_http_status(x.result), 404);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/big.html", NULL), WS_E_LIMIT);
    CHECK_EQ(ws_http_status(x.result), 403);
    CHECK_EQ(f.open, base);

    /* a file that is shorter than it said: the exchange fails, never pads */
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/shrink.html", NULL), WS_OK);
    CHECK_EQ(drain(&e, &x, out, sizeof out, 64, &len), WS_E_ADAPTER);
    CHECK_EQ(len, 5);
    CHECK_EQ(x.state, WS_X_FAILED);
    CHECK_EQ(f.open, base);

    /* cancel mid-body: handler told, file closed, cancel again is harmless */
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/css/site.css", NULL), WS_OK);
    CHECK_EQ(ws_exchange_read(&e, &x, out, 4, &got), WS_OK);
    ws_exchange_cancel(&e, &x);
    CHECK_EQ(x.state, WS_X_CANCELLED);
    CHECK_EQ(x.result, WS_E_CANCELLED);
    CHECK_EQ(f.open, base);
    ws_exchange_cancel(&e, &x);
    CHECK_EQ(ws_exchange_read(&e, &x, out, 4, &got), WS_E_CANCELLED);

    /* the deadline is the handler's: time spent between reads (a slow
     * client) is not a handler stall, and a file keeps streaming */
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/css/site.css", NULL), WS_OK);
    f.now += WS_SEND_TIMEOUT_DEF + 1;
    CHECK_EQ(ws_exchange_read(&e, &x, out, 4, &got), WS_OK);
    CHECK_EQ(got, 4);
    f.now += WS_SEND_TIMEOUT_DEF * 3;
    CHECK_EQ(drain(&e, &x, out, sizeof out, 64, &len), WS_OK);
    CHECK_EQ(ws_http_status(WS_E_TIMEOUT), 503);
    CHECK_EQ(f.open, base);

    /* all static jobs in use: 503, then free again */
    ws_exchange xs[WS_STATIC_JOBS];
    for (int i = 0; i < WS_STATIC_JOBS; ++i) CHECK_EQ(begin(&e, &xs[i], WS_METHOD_GET, "/", NULL), WS_OK);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/", NULL), WS_E_FULL);
    CHECK_EQ(ws_http_status(WS_E_FULL), 503);
    for (int i = 0; i < WS_STATIC_JOBS; ++i) ws_exchange_cancel(&e, &xs[i]);
    CHECK_EQ(f.open, base);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/", NULL), WS_OK);
    ws_exchange_cancel(&e, &x);

    /* not running: refused before routing */
    ws_engine_stop(&e);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/", NULL), WS_E_STATE);
    CHECK_EQ(ws_http_status(WS_E_STATE), 503);
}

static void test_exchange_dynamic(void) {
    ws_engine e;
    fake f;
    engine_with_sim(&e, &f, "handlers = static,sim\nroute = / static .html,.htm,.css\nroute = /app sim .php,.sim\n");
    ws_exchange x;
    char out[256];
    size_t len;

    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/app/run.sim", "a=1&b"), WS_OK);
    CHECK_EQ(x.head.content_type, WS_CT_TEXT);
    CHECK_EQ(drain(&e, &x, out, sizeof out, 5, &len), WS_OK);
    CHECK(len == strlen("sim run.sim q=2") && memcmp(out, "sim run.sim q=2", len) == 0);
    CHECK_EQ(sim_state.saw_fs, 0);      /* no file adapter, no root for dynamic handlers */
    CHECK_EQ(sim_state.open_jobs, 0);
    /* with the PHP route active the .php file goes to its handler, not to static */
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/app/x.php", NULL), WS_OK);
    CHECK_EQ(drain(&e, &x, out, sizeof out, 64, &len), WS_OK);
    CHECK(memcmp(out, "sim x.php", 9) == 0);
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/x.php", NULL), WS_E_FORBIDDEN);   /* outside the route */

    struct { int mode; int32_t begin_result; int32_t read_result; int cancels; } cases[] = {
        { SIM_BAD_TYPE, WS_E_HANDLER, 0, 1 },
        { SIM_BAD_FLAGS, WS_E_HANDLER, 0, 1 },
        { SIM_TOO_BIG, WS_E_HANDLER, 0, 1 },
        { SIM_NO_JOB, WS_E_ADAPTER, 0, 0 },
        { SIM_SHORT, WS_OK, WS_E_HANDLER, 1 },
        { SIM_READ_FAILS, WS_OK, WS_E_ADAPTER, 1 },
        { SIM_HUGE_GOT, WS_OK, WS_E_HANDLER, 1 },
        { SIM_AGAIN_FIRST, WS_OK, WS_OK, 0 },
        { SIM_OVERFLOW, WS_OK, WS_OK, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        const int cancels = sim_state.cancels, closes = sim_state.closes, opens = sim_state.opens;
        sim_state.mode = cases[i].mode;
        int32_t r = begin(&e, &x, WS_METHOD_GET, "/app/t.sim", NULL);
        int32_t rr = r ? r : drain(&e, &x, out, sizeof out, 7, &len);
        if (r != cases[i].begin_result || (!r && rr != cases[i].read_result)) {
            printf("FAIL sim mode %d: begin %d read %d\n", cases[i].mode, r, rr); ++failures;
        }
        ++checks;
        CHECK_EQ(sim_state.cancels - cancels, cases[i].cancels);
        /* every job the handler opened was closed once */
        if (cases[i].mode != SIM_NO_JOB) CHECK_EQ(sim_state.closes - closes, sim_state.opens - opens);
        if (cases[i].mode == SIM_OVERFLOW) {   /* the core sends what was announced, no more */
            CHECK_EQ(len, strlen("sim t.sim q=0") - 3);
        }
        if (cases[i].begin_result || cases[i].read_result) {
            const uint16_t st = ws_http_status(cases[i].begin_result ? cases[i].begin_result : cases[i].read_result);
            CHECK_EQ(st, 500);
        }
    }
    /* a handler that stops producing: WS_E_AGAIN until send_timeout_ms
     * after it first had nothing, then the exchange fails and is cancelled */
    {
        sim_state.mode = SIM_STALL;
        const int cancels = sim_state.cancels, closes = sim_state.closes;
        CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/app/t.sim", NULL), WS_OK);
        uint32_t n = 0;
        CHECK_EQ(ws_exchange_read(&e, &x, out, 8, &n), WS_OK);
        CHECK_EQ(n, 1);
        CHECK_EQ(ws_exchange_read(&e, &x, out, 8, &n), WS_E_AGAIN);
        f.now += WS_SEND_TIMEOUT_DEF;
        CHECK_EQ(ws_exchange_read(&e, &x, out, 8, &n), WS_E_AGAIN);   /* not past it yet */
        f.now += 1;
        CHECK_EQ(ws_exchange_read(&e, &x, out, 8, &n), WS_E_TIMEOUT);
        CHECK_EQ(x.state, WS_X_FAILED);
        CHECK_EQ(sim_state.cancels - cancels, 1);
        CHECK_EQ(sim_state.closes - closes, 1);
    }
    sim_state.open_jobs = 0;

    /* the handler's own refusals map to statuses */
    sim_state.mode = SIM_OPEN_FAILS;
    const int32_t refusals[][2] = { { WS_E_NOT_FOUND, 404 }, { WS_E_FORBIDDEN, 403 }, { WS_E_AGAIN, 503 },
                                    { WS_E_INVALID, 400 }, { -99, 500 } };
    for (size_t i = 0; i < sizeof refusals / sizeof refusals[0]; ++i) {
        sim_state.open_error = refusals[i][0];
        CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/app/t.sim", NULL), refusals[i][0]);
        CHECK_EQ(ws_http_status(x.result), refusals[i][1]);
    }
    sim_state.open_error = 5;                      /* a positive result is an adapter fault */
    CHECK_EQ(begin(&e, &x, WS_METHOD_GET, "/app/t.sim", NULL), WS_E_ADAPTER);
    CHECK_EQ(ws_http_status(WS_E_METHOD), 405);
    CHECK_EQ(ws_http_status(WS_E_TOO_LONG), 414);
    CHECK_EQ(ws_http_status(WS_OK), 200);

    /* HEAD on a dynamic route: opened, closed, no read */
    sim_state.mode = SIM_OK;
    const int reads = sim_state.reads;
    CHECK_EQ(begin(&e, &x, WS_METHOD_HEAD, "/app/t.sim", NULL), WS_OK);
    CHECK_EQ(x.state, WS_X_DONE);
    CHECK_EQ(sim_state.reads, reads);
    ws_engine_stop(&e);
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
    test_route_config();
    test_request();
    test_router();
    test_route_binding();
    test_exchange_static();
    test_exchange_dynamic();
    test_names();
    if (failures) {
        printf("webserver engine tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("webserver engine tests: %d checks passed (%u-bit host)\n", checks, (unsigned)(sizeof(void*) * 8));
    return 0;
}
