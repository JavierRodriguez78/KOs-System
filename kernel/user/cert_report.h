#ifndef KOS_CERT_REPORT_H
#define KOS_CERT_REPORT_H
/* What ipinfo shows of a host's TLS certificate (#445): the chain as it was
   verified, in fixed buffers. Filled from the TLS adapter's chain callback
   (kos_tls_begin_inspect, web_tls.h); no system calls, so the host test
   (tools/ipinfo_cert_host_test.py) runs it as it is. */
#include <stddef.h>
#include <stdint.h>
#include <mbedtls/x509_crt.h>

#define CERT_CHAIN 6
#define CERT_TEXT 112

typedef struct {
    char subject[CERT_TEXT];
    char issuer[CERT_TEXT];
    char serial[64];
    char from[24], to[24];        /* YYYY-MM-DD HH:MM:SS UTC */
    uint64_t from_s, to_s;        /* Unix seconds */
    char key[32];                 /* "EC 256 bits", "RSA 2048 bits" */
    uint32_t flags;               /* MBEDTLS_X509_BADCERT_* for this certificate */
    int ca, self_signed, bundled_root;
} cert_entry;

typedef struct {
    unsigned count;               /* chain[0] is the leaf, chain[count-1] the top */
    unsigned dropped;             /* certificates past CERT_CHAIN */
    cert_entry chain[CERT_CHAIN];
    char san[320];                /* DNS:a, DNS:b, IP:1.2.3.4 (cut with '+') */
    unsigned san_count;
} cert_report;

void cert_report_init(cert_report *r);
/* The adapter's chain callback: the root comes first, the leaf at depth 0 */
void cert_report_add(void *report, const mbedtls_x509_crt *crt, int depth, uint32_t flags);
/* The reasons of `flags` (the whole chain's), comma-separated; "" when none */
void cert_flags_text(uint32_t flags, char *out, size_t size);
const char *cert_verdict(uint32_t flags, int no_time, int rtc_only);
/* Whole days from `now` to `until` (negative once past) */
/* "YYYY-MM-DD HH:MM:SS UTC" */
void cert_time_text(const mbedtls_x509_time *t, char out[24]);
long cert_days_left(uint64_t now, uint64_t until);
#endif
