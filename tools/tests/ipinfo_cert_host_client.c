/* Host client for tools/ipinfo_cert_host_test.py: the TLS adapter's
 * inspection mode (web_tls.c) and ipinfo's certificate report (cert_report.c)
 * over a real socket. Prints the report as KEY=VALUE lines.
 * usage: client ROOTS.kca DIGEST_HEX IPV4 PORT IDENTITY clock|no-clock */
#define _POSIX_C_SOURCE 200809L
#include "web_tls.h"
#include "cert_report.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <psa/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct peer { int fd; int clock; };
static int send_cb(void *context, const unsigned char *b, size_t n) {
    struct peer *p = context;
    ssize_t r = send(p->fd, b, n, MSG_NOSIGNAL);
    if (r >= 0) return (int)r;
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_WRITE
                                                                     : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int recv_cb(void *context, unsigned char *b, size_t n) {
    struct peer *p = context;
    if (n > 512) n = 512;                     /* as KOs's broker */
    ssize_t r = recv(p->fd, b, n, 0);
    if (r >= 0) return (int)r;
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR ? MBEDTLS_ERR_SSL_WANT_READ
                                                                     : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int mono(void *context, uint64_t *out) {
    (void)context;
    struct timespec tm;
    if (clock_gettime(CLOCK_MONOTONIC, &tm)) return -1;
    *out = (uint64_t)tm.tv_sec * 1000000 + (uint64_t)tm.tv_nsec / 1000;
    return 0;
}
static int utc(void *context, uint64_t *lo, uint64_t *hi) {
    struct peer *p = context;
    if (!p->clock) return -1;
    time_t now = time(NULL);
    *lo = (uint64_t)now - 1;
    *hi = (uint64_t)now + 1;
    return 0;
}
static int never(void *context) { (void)context; return 0; }

int main(int argc, char **argv) {
    if (argc != 7) return 2;
    static unsigned char roots[256 * 1024 + 1];
    unsigned char digest[32];
    FILE *f = fopen(argv[1], "rb");
    if (!f) return 2;
    size_t len = fread(roots, 1, sizeof roots, f);
    fclose(f);
    if (strlen(argv[2]) != 64) return 2;
    for (unsigned n = 0; n < 32; n++) {
        unsigned byte = 0;
        if (sscanf(argv[2] + 2 * n, "%2x", &byte) != 1) return 2;
        digest[n] = (unsigned char)byte;
    }
    if (psa_crypto_init() != PSA_SUCCESS) return 2;
    /* clock, no-clock, or strict: the browser's and RDAP's verified handshake */
    const int strict = !strcmp(argv[6], "strict");
    struct peer p = {socket(AF_INET, SOCK_STREAM, 0), strict || !strcmp(argv[6], "clock")};
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    if (inet_pton(AF_INET, argv[3], &addr.sin_addr) != 1) return 2;
    addr.sin_port = htons((unsigned short)atoi(argv[4]));
    if (p.fd < 0 || connect(p.fd, (struct sockaddr *)&addr, sizeof addr) || fcntl(p.fd, F_SETFL, O_NONBLOCK) < 0)
        return 3;
    kos_tls_io io = {&p, send_cb, recv_cb, mono, utc, never};
    static cert_report report;
    static kos_tls_client c;
    cert_report_init(&report);
    int e = strict ? kos_tls_begin_bundle(&c, &io, argv[5], roots, len, digest, 8000000)
                   : kos_tls_begin_inspect(&c, &io, argv[5], roots, len, digest, 8000000, cert_report_add, &report);
    while (!e || e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) {
        e = kos_tls_step(&c);
        if (!e) break;
        struct timespec t = {0, 1000000};
        nanosleep(&t, NULL);
    }
    printf("RESULT=%d\n", e);
    if (strict) {
        kos_tls_free(&c);
        close(p.fd);
        return 0;
    }
    if (!e) {
        uint32_t flags = kos_tls_verify_flags(&c);
        char why[256];
        cert_flags_text(flags, why, sizeof why);
        printf("FLAGS=%u\nWHY=%s\nNO_TIME=%u\nVERSION=%s\n", flags, why, c.no_time, mbedtls_ssl_get_version(&c.ssl));
        printf("VERDICT=%s\nRTC_VERDICT=%s\n", cert_verdict(flags, c.no_time, 0), cert_verdict(flags, 0, 1));
        /* Inspection never carries application data */
        unsigned char b[4];
        printf("READ=%d\nWRITE=%d\n", kos_tls_read(&c, b, 4), kos_tls_write(&c, (const unsigned char *)"ping", 4));
        printf("COUNT=%u\nSAN=%s\n", report.count, report.san);
        char distrust[24] = "";
        if (kos_tls_distrust_after(&c)) cert_time_text(kos_tls_distrust_after(&c), distrust);
        printf("DISTRUST=%s\n", distrust);
        for (unsigned i = 0; i < report.count; ++i)
            printf("CERT%u=%s|%s|%s|%s|%s|%u|%d|%d\n", i, report.chain[i].subject, report.chain[i].issuer,
                   report.chain[i].from, report.chain[i].to, report.chain[i].key, report.chain[i].flags,
                   report.chain[i].self_signed, report.chain[i].bundled_root);
        printf("DAYS=%ld\n", cert_days_left((uint64_t)time(NULL), report.chain[0].to_s));
    }
    kos_tls_free(&c);
    close(p.fd);
    return 0;
}
