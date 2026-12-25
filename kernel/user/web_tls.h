#ifndef KOS_WEB_TLS_H
#define KOS_WEB_TLS_H

#include <stdint.h>
#include <stddef.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

/* One session, one owner, one PSA lifetime. Call free on every path.
 * IO functions use Mbed TLS's nonblocking BIO return convention. The
 * caller owns the transport and must close/cancel it after failure/free.
 * All clocks are supplied by the platform; no fallback to wall time. */
typedef struct {
    void *context;
    int (*send)(void *, const unsigned char *, size_t);
    int (*recv)(void *, unsigned char *, size_t);
    int (*now_us)(void *, uint64_t *);
    int (*utc)(void *, uint64_t *, uint64_t *);
    int (*cancelled)(void *);
} kos_tls_io;

typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_x509_crt trust;
    kos_tls_io io;
    uint64_t deadline, last_now;
    mbedtls_x509_time valid_from_max, valid_to_min;
    unsigned seen_certificates, seen_leaf;
    unsigned ip_identity;
    unsigned char ipv4[4];
    int error;
    unsigned initialized, connected, failed, closing;
    /* Inspection (kos_tls_begin_inspect) */
    unsigned inspect, no_time;
    void (*chain)(void *, const mbedtls_x509_crt *, int, uint32_t);
    void *chain_context;
} kos_tls_client;

/* A caller supplies one DER laboratory CA, explicitly trusted by its caller.
 * The caller must initialize PSA securely before begin. Returns zero on setup,
 * a negative error otherwise. step returns zero for verified handshake,
 * WANT_READ/WANT_WRITE while waiting, or a terminal negative error. */
int kos_tls_begin(kos_tls_client *, const kos_tls_io *, const char *hostname,
                  const unsigned char *ca, size_t ca_len, uint64_t timeout_us);
/* The approved SHA-256 must come from the trusted release, not from the
 * downloaded bundle or the remote peer. A KCA1 bundle is all-or-nothing. */
int kos_tls_begin_bundle(kos_tls_client *, const kos_tls_io *, const char *identity,
                         const unsigned char *bundle, size_t bundle_len,
                         const unsigned char approved_sha256[32], uint64_t timeout_us);
/* Inspection (ipinfo's certificate, #445): a handshake only, to show what
 * the peer presents, even when it does not verify. A verification failure
 * does not end the handshake: step returns zero and kos_tls_verify_flags
 * says what failed. No clock is not an error here: the dates are then not
 * checked (no_time). `chain` sees every certificate of the chain as it is
 * verified (the root first, the leaf at depth 0) with its MBEDTLS_X509_BADCERT_*
 * flags. Read and write are refused: no application data is ever exchanged
 * with an unverified peer. */
int kos_tls_begin_inspect(kos_tls_client *, const kos_tls_io *, const char *identity,
                          const unsigned char *bundle, size_t bundle_len,
                          const unsigned char approved_sha256[32], uint64_t timeout_us,
                          void (*chain)(void *, const mbedtls_x509_crt *, int depth, uint32_t flags),
                          void *chain_context);
uint32_t kos_tls_verify_flags(const kos_tls_client *);
int kos_tls_step(kos_tls_client *);
int kos_tls_read(kos_tls_client *, unsigned char *, size_t);
int kos_tls_write(kos_tls_client *, const unsigned char *, size_t);
int kos_tls_notify_close(kos_tls_client *);
void kos_tls_free(kos_tls_client *);
#endif
