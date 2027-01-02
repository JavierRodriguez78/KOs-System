/* TLS adapter of the web server engine (ws_kos_tls.h). */
#include "ws_kos_tls.h"
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/oid.h>
#include <mbedtls/pk.h>
#include <mbedtls/platform_util.h>
#include <psa/crypto.h>
#include <string.h>
#if defined(MBEDTLS_MEMORY_BUFFER_ALLOC_C)
#include <mbedtls/memory_buffer_alloc.h>
/* The sessions' record buffers (16 KiB in, 8 KiB out, each), handshakes in
 * flight and the parsed credentials: measured in kernel/docs/webserver-tls.md */
static unsigned char heap[384 * 1024] __attribute__((aligned(16)));
static int heap_ready;
#endif

/* A transport failure inside a BIO callback (the socket reset or closed) */
#define WS_TLS_E_TRANSPORT (-0x0050)

typedef struct ws_tls_session {
    uint8_t used, secure, io_failed;
    ws_handle sock;
    mbedtls_ssl_context ssl;
} ws_tls_session;

static struct {
    const ws_net_ops* net;
    void* net_ctx;
    ws_kos_tls_source source;
    uint8_t set_up, psa_ready, has_credentials;
    int32_t reason, library_error;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt chain;
    mbedtls_pk_context key;
    ws_tls_session sessions[WS_KOS_TLS_SESSIONS];
    uint8_t cert_buf[WS_KOS_TLS_CERT_MAX + 1];
    uint8_t key_buf[WS_KOS_TLS_KEY_MAX + 1];
} T;

static int32_t ws_tls_fail(int32_t reason, int library_error) {
    T.reason = reason;
    T.library_error = library_error;
    return reason == WS_KOS_TLS_NO_CREDENTIALS ? WS_E_NOT_FOUND
         : reason == WS_KOS_TLS_NO_MEMORY ? WS_E_MEMORY : WS_E_TLS;
}

static ws_tls_session* ws_tls_at(ws_handle h) {
    if (h < 0 || h >= WS_KOS_TLS_SESSIONS || !T.sessions[h].used) return 0;
    return &T.sessions[h];
}

static void ws_tls_session_free(ws_tls_session* s) {
    if (!s->used) return;
    mbedtls_ssl_free(&s->ssl);
    mbedtls_platform_zeroize(s, sizeof *s);
    s->sock = WS_NO_HANDLE;
}

static void ws_tls_credentials_free(void) {
    for (int i = 0; i < WS_KOS_TLS_SESSIONS; ++i) ws_tls_session_free(&T.sessions[i]);
    if (!T.has_credentials) return;
    mbedtls_ssl_config_free(&T.conf);
    mbedtls_x509_crt_free(&T.chain);
    mbedtls_pk_free(&T.key);            /* destroys the key's PSA slot */
    T.has_credentials = 0;
}

int32_t ws_kos_tls_setup(const ws_net_ops* net, void* net_ctx, const ws_kos_tls_source* source) {
    if (!net || !net->send || !net->recv || !source || !source->load) return WS_E_INVALID;
    ws_tls_credentials_free();
#if defined(MBEDTLS_MEMORY_BUFFER_ALLOC_C)
    if (!heap_ready) {
        mbedtls_memory_buffer_alloc_init(heap, sizeof heap);
        heap_ready = 1;
    }
#endif
    T.net = net;
    T.net_ctx = net_ctx;
    T.source = *source;
    T.set_up = 1;
    T.reason = WS_KOS_TLS_OK;
    T.library_error = 0;
    return WS_OK;
}

/* PEM must reach the parser with its NUL; DER without */
static size_t ws_tls_parse_len(uint8_t* buf, uint32_t len) {
    buf[len] = 0;
    for (uint32_t i = 0; i + 10 <= len; ++i)
        if (!memcmp(buf + i, "-----BEGIN", 10)) return (size_t)len + 1;
    return len;
}

static int ws_tls_key_usable(const mbedtls_pk_context* key) {
    const psa_key_type_t type = mbedtls_pk_get_key_type(key);
    const size_t bits = mbedtls_pk_get_bitlen(key);
    if (PSA_KEY_TYPE_IS_RSA(type)) return bits >= 2048;
    if (PSA_KEY_TYPE_IS_ECC(type))
        return PSA_KEY_TYPE_ECC_GET_FAMILY(type) == PSA_ECC_FAMILY_SECP_R1 &&
               (bits == 256 || bits == 384 || bits == 521);
    return 0;
}

/* Parses and checks what the source gave; the caller wipes the buffers. */
static int32_t ws_tls_load(uint32_t cert_len, uint32_t key_len) {
    mbedtls_x509_crt_init(&T.chain);
    mbedtls_pk_init(&T.key);
    mbedtls_ssl_config_init(&T.conf);
    T.has_credentials = 1;              /* from here, free releases all three */
    int e = mbedtls_x509_crt_parse(&T.chain, T.cert_buf, ws_tls_parse_len(T.cert_buf, cert_len));
    if (e) return ws_tls_fail(e == MBEDTLS_ERR_X509_ALLOC_FAILED ? WS_KOS_TLS_NO_MEMORY : WS_KOS_TLS_BAD_CERTIFICATE, e);
    const mbedtls_x509_crt* leaf = &T.chain;
    if (mbedtls_x509_crt_get_ca_istrue(leaf) ||
        mbedtls_x509_crt_check_key_usage(leaf, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) ||
        mbedtls_x509_crt_check_extended_key_usage(leaf, MBEDTLS_OID_SERVER_AUTH,
                                                  MBEDTLS_OID_SIZE(MBEDTLS_OID_SERVER_AUTH)))
        return ws_tls_fail(WS_KOS_TLS_NOT_SERVER, 0);
    for (const mbedtls_x509_crt* c = leaf; c->next; c = c->next)
        if (c->issuer_raw.len != c->next->subject_raw.len ||
            memcmp(c->issuer_raw.p, c->next->subject_raw.p, c->issuer_raw.len))
            return ws_tls_fail(WS_KOS_TLS_CHAIN_ORDER, 0);
    e = mbedtls_pk_parse_key(&T.key, T.key_buf, ws_tls_parse_len(T.key_buf, key_len), NULL, 0);
    if (e) return ws_tls_fail(WS_KOS_TLS_BAD_KEY, e);
    if (!ws_tls_key_usable(&T.key)) return ws_tls_fail(WS_KOS_TLS_WEAK_KEY, 0);
    e = mbedtls_pk_check_pair(&leaf->pk, &T.key);
    if (e) return ws_tls_fail(WS_KOS_TLS_KEY_MISMATCH, e);
    e = mbedtls_ssl_config_defaults(&T.conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
    if (e) return ws_tls_fail(WS_KOS_TLS_SETUP_FAILED, e);
    mbedtls_ssl_conf_min_tls_version(&T.conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&T.conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_tls13_key_exchange_modes(&T.conf, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL);
    mbedtls_ssl_conf_authmode(&T.conf, MBEDTLS_SSL_VERIFY_NONE);    /* no client certificates */
    e = mbedtls_ssl_conf_own_cert(&T.conf, &T.chain, &T.key);
    if (e) return ws_tls_fail(e == MBEDTLS_ERR_SSL_ALLOC_FAILED ? WS_KOS_TLS_NO_MEMORY : WS_KOS_TLS_SETUP_FAILED, e);
    return WS_OK;
}

static int32_t ws_tls_open_credentials(void* ctx, const char* name, uint32_t length, ws_handle* out) {
    (void)ctx;
    if (!out || !name || !length || length > WS_NAME_MAX) return WS_E_INVALID;
    if (!T.set_up) return ws_tls_fail(WS_KOS_TLS_NOT_SET_UP, 0);
    if (T.has_credentials) return WS_E_FULL;        /* one certificate per server */
    /* the DRBG seeds from the platform's entropy driver: nothing else */
    if (!T.psa_ready) {
        const psa_status_t st = psa_crypto_init();
        if (st != PSA_SUCCESS) return ws_tls_fail(WS_KOS_TLS_NO_ENTROPY, (int)st);
        T.psa_ready = 1;
    }
    char n[WS_NAME_MAX + 1];
    memcpy(n, name, length);
    n[length] = 0;
    uint32_t cert_len = 0, key_len = 0;
    int32_t r = T.source.load(T.source.ctx, n, T.cert_buf, WS_KOS_TLS_CERT_MAX, &cert_len,
                              T.key_buf, WS_KOS_TLS_KEY_MAX, &key_len);
    if (r == WS_OK && (!cert_len || cert_len > WS_KOS_TLS_CERT_MAX || !key_len || key_len > WS_KOS_TLS_KEY_MAX))
        r = WS_E_INVALID;
    if (r != WS_OK) r = ws_tls_fail(r == WS_E_NOT_FOUND ? WS_KOS_TLS_NO_CREDENTIALS : WS_KOS_TLS_BAD_CERTIFICATE, 0);
    else r = ws_tls_load(cert_len, key_len);
    mbedtls_platform_zeroize(T.key_buf, sizeof T.key_buf);
    mbedtls_platform_zeroize(T.cert_buf, sizeof T.cert_buf);
    if (r != WS_OK) {
        const int32_t reason = T.reason, lib = T.library_error;
        ws_tls_credentials_free();
        T.reason = reason;
        T.library_error = lib;
        return r;
    }
    T.reason = WS_KOS_TLS_OK;
    T.library_error = 0;
    *out = 1;
    return WS_OK;
}

static int32_t ws_tls_close_credentials(void* ctx, ws_handle h) {
    (void)ctx;
    if (h != 1 || !T.has_credentials) return WS_E_INVALID;
    ws_tls_credentials_free();
    return WS_OK;
}

/* The socket side: Mbed TLS's non-blocking BIO over the net adapter. After
 * WANT_WRITE Mbed TLS passes the same bytes again, as the adapter needs. */
static int ws_tls_bio_send(void* p, const unsigned char* buf, size_t len) {
    ws_tls_session* s = p;
    uint32_t sent = 0;
    const int32_t r = T.net->send(T.net_ctx, s->sock, buf, (uint32_t)(len > 0x7fffffffu ? 0x7fffffffu : len), &sent);
    if (r == WS_E_AGAIN || (r == WS_OK && !sent)) return MBEDTLS_ERR_SSL_WANT_WRITE;
    if (r != WS_OK || sent > len) { s->io_failed = 1; return WS_TLS_E_TRANSPORT; }
    return (int)sent;
}
static int ws_tls_bio_recv(void* p, unsigned char* buf, size_t len) {
    ws_tls_session* s = p;
    uint32_t got = 0;
    const int32_t r = T.net->recv(T.net_ctx, s->sock, buf, (uint32_t)(len > 0x7fffffffu ? 0x7fffffffu : len), &got);
    if (r == WS_E_AGAIN) return MBEDTLS_ERR_SSL_WANT_READ;
    if (r != WS_OK || got > len) { s->io_failed = 1; return WS_TLS_E_TRANSPORT; }
    return (int)got;                    /* 0: end of stream */
}

static int32_t ws_tls_session_open(void* ctx, ws_handle credentials, ws_handle sock, ws_handle* out) {
    (void)ctx;
    if (!out || credentials != 1 || !T.has_credentials || sock < 0) return WS_E_INVALID;
    for (int i = 0; i < WS_KOS_TLS_SESSIONS; ++i) {
        ws_tls_session* s = &T.sessions[i];
        if (s->used) continue;
        mbedtls_ssl_init(&s->ssl);
        s->used = 1;
        s->sock = sock;
        const int e = mbedtls_ssl_setup(&s->ssl, &T.conf);
        if (e) {
            ws_tls_session_free(s);
            return ws_tls_fail(e == MBEDTLS_ERR_SSL_ALLOC_FAILED ? WS_KOS_TLS_NO_MEMORY : WS_KOS_TLS_SETUP_FAILED, e);
        }
        mbedtls_ssl_set_bio(&s->ssl, s, ws_tls_bio_send, ws_tls_bio_recv, NULL);
        *out = i;
        return WS_OK;
    }
    return WS_E_FULL;
}

static int32_t ws_tls_result(ws_tls_session* s, int e) {
    if (e == MBEDTLS_ERR_SSL_WANT_READ || e == MBEDTLS_ERR_SSL_WANT_WRITE) return WS_E_AGAIN;
    T.library_error = e;
    return s->io_failed || e == MBEDTLS_ERR_SSL_CONN_EOF ? WS_E_IO : WS_E_TLS;
}

static int32_t ws_tls_handshake(void* ctx, ws_handle h) {
    (void)ctx;
    ws_tls_session* s = ws_tls_at(h);
    if (!s || s->secure) return WS_E_INVALID;
    const int e = mbedtls_ssl_handshake(&s->ssl);
    if (e) return ws_tls_result(s, e);
    if (mbedtls_ssl_get_version_number(&s->ssl) != MBEDTLS_SSL_VERSION_TLS1_3) return WS_E_TLS;
    s->secure = 1;
    return WS_OK;
}

static int32_t ws_tls_recv(void* ctx, ws_handle h, void* buf, uint32_t cap, uint32_t* got) {
    (void)ctx;
    ws_tls_session* s = ws_tls_at(h);
    if (!got) return WS_E_INVALID;
    *got = 0;
    if (!s || !s->secure || !buf || !cap) return WS_E_INVALID;
    const int e = mbedtls_ssl_read(&s->ssl, buf, cap);
    if (e > 0) { *got = (uint32_t)e; return WS_OK; }
    /* the client's close_notify, or its end of stream: the end of input */
    if (e == 0 || e == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || e == MBEDTLS_ERR_SSL_CONN_EOF) return WS_OK;
    return ws_tls_result(s, e);
}

static int32_t ws_tls_send(void* ctx, ws_handle h, const void* buf, uint32_t len, uint32_t* sent) {
    (void)ctx;
    ws_tls_session* s = ws_tls_at(h);
    if (!sent) return WS_E_INVALID;
    *sent = 0;
    if (!s || !s->secure || !buf || !len) return WS_E_INVALID;
    const int e = mbedtls_ssl_write(&s->ssl, buf, len);
    if (e > 0) { *sent = (uint32_t)e; return WS_OK; }
    const int32_t r = ws_tls_result(s, e);
    return r == WS_E_AGAIN ? r : WS_E_IO;
}

static int32_t ws_tls_shutdown(void* ctx, ws_handle h) {
    (void)ctx;
    ws_tls_session* s = ws_tls_at(h);
    if (!s || !s->secure) return WS_E_INVALID;
    const int e = mbedtls_ssl_close_notify(&s->ssl);
    if (!e) return WS_OK;
    const int32_t r = ws_tls_result(s, e);
    return r == WS_E_AGAIN ? r : WS_E_IO;
}

static int32_t ws_tls_session_close(void* ctx, ws_handle h) {
    (void)ctx;
    ws_tls_session* s = ws_tls_at(h);
    if (!s) return WS_E_INVALID;
    ws_tls_session_free(s);
    return WS_OK;
}

const ws_tls_ops ws_kos_tls_ops = {
    ws_tls_open_credentials, ws_tls_close_credentials, ws_tls_session_open, ws_tls_handshake,
    ws_tls_recv, ws_tls_send, ws_tls_shutdown, ws_tls_session_close
};

uint32_t ws_kos_tls_sessions_open(void) {
    uint32_t n = 0;
    for (int i = 0; i < WS_KOS_TLS_SESSIONS; ++i) n += T.sessions[i].used;
    return n;
}

uint32_t ws_kos_tls_credentials_open(void) { return T.has_credentials; }
int32_t ws_kos_tls_reason(void) { return T.reason; }
int32_t ws_kos_tls_library_error(void) { return T.library_error; }

const char* ws_kos_tls_reason_text(int32_t reason) {
    switch (reason) {
    case WS_KOS_TLS_OK: return "no error";
    case WS_KOS_TLS_NOT_SET_UP: return "TLS is not set up";
    case WS_KOS_TLS_NO_ENTROPY: return "no trusted entropy for TLS";
    case WS_KOS_TLS_NO_CREDENTIALS: return "no such certificate or key";
    case WS_KOS_TLS_BAD_CERTIFICATE: return "the certificate chain does not parse";
    case WS_KOS_TLS_NOT_SERVER: return "the certificate is not for a TLS server";
    case WS_KOS_TLS_CHAIN_ORDER: return "the chain is not in order (leaf first, each issued by the next)";
    case WS_KOS_TLS_BAD_KEY: return "the private key does not parse (or is encrypted)";
    case WS_KOS_TLS_WEAK_KEY: return "the key type or size is not accepted";
    case WS_KOS_TLS_KEY_MISMATCH: return "the private key does not match the certificate";
    case WS_KOS_TLS_NO_MEMORY: return "the TLS memory is exhausted";
    case WS_KOS_TLS_SETUP_FAILED: return "TLS could not be configured";
    default: return "unknown TLS failure";
    }
}

const char* ws_kos_tls_suite(ws_handle h) {
    ws_tls_session* s = ws_tls_at(h);
    return s && s->secure ? mbedtls_ssl_get_ciphersuite(&s->ssl) : "";
}
