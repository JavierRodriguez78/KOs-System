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
    uint8_t used, secure, io_failed, cred;
    ws_handle sock;
    mbedtls_ssl_context ssl;
} ws_tls_session;

/* A certificate and its key. Two, so a replaced certificate (#620) can be
 * loaded while sessions still use the old one: a closed set is freed when
 * its last session ends. Handle = index + 1. */
typedef struct ws_tls_cred {
    uint8_t used, closed;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt chain;
    mbedtls_pk_context key;
} ws_tls_cred;

static struct {
    const ws_net_ops* net;
    void* net_ctx;
    ws_kos_tls_source source;
    uint8_t set_up, psa_ready;
    int32_t reason, library_error;
    ws_tls_cred creds[WS_KOS_TLS_CREDENTIALS];
    ws_tls_session sessions[WS_KOS_TLS_SESSIONS];
    ws_kos_tls_info info;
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

static void ws_tls_cred_free(ws_tls_cred* c) {
    if (!c->used) return;
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_x509_crt_free(&c->chain);
    mbedtls_pk_free(&c->key);           /* destroys the key's PSA slot */
    c->used = c->closed = 0;
}

static uint32_t ws_tls_cred_sessions(int cred) {
    uint32_t n = 0;
    for (int i = 0; i < WS_KOS_TLS_SESSIONS; ++i) n += T.sessions[i].used && T.sessions[i].cred == cred;
    return n;
}

static void ws_tls_session_free(ws_tls_session* s) {
    if (!s->used) return;
    const int cred = s->cred;
    mbedtls_ssl_free(&s->ssl);
    mbedtls_platform_zeroize(s, sizeof *s);
    s->sock = WS_NO_HANDLE;
    /* the last session of a replaced certificate: free it now */
    if (T.creds[cred].closed && !ws_tls_cred_sessions(cred)) ws_tls_cred_free(&T.creds[cred]);
}

static void ws_tls_credentials_free(void) {
    for (int i = 0; i < WS_KOS_TLS_SESSIONS; ++i) ws_tls_session_free(&T.sessions[i]);
    for (int i = 0; i < WS_KOS_TLS_CREDENTIALS; ++i) ws_tls_cred_free(&T.creds[i]);
}

int32_t ws_kos_tls_setup(const ws_net_ops* net, void* net_ctx, const ws_kos_tls_source* source) {
    if ((net && (!net->send || !net->recv)) || !source || !source->load) return WS_E_INVALID;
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

/* Days from 1970-01-01 to a civil date (proleptic Gregorian) */
static int64_t ws_tls_days(int y, int m, int d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = y - era * 400;
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static int64_t ws_tls_seconds(const mbedtls_x509_time* t) {
    return ws_tls_days(t->year, t->mon, t->day) * 86400 + t->hour * 3600 + t->min * 60 + t->sec;
}

static void ws_tls_append(char* out, uint32_t cap, const char* text, uint32_t len) {
    uint32_t n = 0;
    while (n < cap && out[n]) ++n;
    if (n && n + 2 < cap) { out[n++] = ','; out[n++] = ' '; }
    for (uint32_t i = 0; i < len && n + 1 < cap; ++i) out[n++] = text[i];
    if (n < cap) out[n] = 0;
}

/* The leaf's DNS names and addresses, for the log; 0 when it has none */
static uint32_t ws_tls_names(const mbedtls_x509_crt* leaf, char* out, uint32_t cap) {
    uint32_t count = 0;
    out[0] = 0;
    if (!mbedtls_x509_crt_has_ext_type(leaf, MBEDTLS_X509_EXT_SUBJECT_ALT_NAME)) return 0;
    for (const mbedtls_x509_sequence* q = &leaf->subject_alt_names; q && q->buf.p; q = q->next) {
        mbedtls_x509_subject_alternative_name san;
        if (mbedtls_x509_parse_subject_alt_name(&q->buf, &san)) continue;
        if (san.type == MBEDTLS_X509_SAN_DNS_NAME) {
            ws_tls_append(out, cap, (const char*)san.san.unstructured_name.p, (uint32_t)san.san.unstructured_name.len);
            ++count;
        } else if (san.type == MBEDTLS_X509_SAN_IP_ADDRESS && san.san.unstructured_name.len == 4) {
            const unsigned char* a = san.san.unstructured_name.p;
            char ip[16];
            uint32_t n = 0;
            for (int k = 0; k < 4; ++k) {
                unsigned v = a[k];
                if (v >= 100) ip[n++] = (char)('0' + v / 100);
                if (v >= 10) ip[n++] = (char)('0' + v / 10 % 10);
                ip[n++] = (char)('0' + v % 10);
                if (k < 3) ip[n++] = '.';
            }
            ws_tls_append(out, cap, ip, n);
            ++count;
        } else if (san.type == MBEDTLS_X509_SAN_IP_ADDRESS) {
            ws_tls_append(out, cap, "(IPv6 address)", 14);
            ++count;
        }
        mbedtls_x509_free_subject_alt_name(&san);
    }
    return count;
}

/* The leaf's names and end date; returns how many names */
static uint32_t ws_tls_info(const mbedtls_x509_crt* leaf, ws_kos_tls_info* info) {
    const uint32_t names = ws_tls_names(leaf, info->names, sizeof info->names);
    info->not_after = ws_tls_seconds(&leaf->valid_to);
    const mbedtls_x509_time* t = &leaf->valid_to;
    char* d = info->not_after_date;
    const int v[3] = {t->year, t->mon, t->day};
    uint32_t n = 0;
    for (int k = 0; k < 3; ++k) {
        const int width = k ? 2 : 4;
        for (int w = width - 1; w >= 0; --w) {
            int x = v[k];
            for (int z = 0; z < w; ++z) x /= 10;
            d[n++] = (char)('0' + x % 10);
        }
        if (k < 2) d[n++] = '-';
    }
    d[n] = 0;
    return names;
}

/* Parses and checks what the source gave into c; the caller wipes the buffers. */
static int32_t ws_tls_load(ws_tls_cred* c, uint32_t cert_len, uint32_t key_len) {
    mbedtls_x509_crt_init(&c->chain);
    mbedtls_pk_init(&c->key);
    mbedtls_ssl_config_init(&c->conf);
    c->used = 1;                        /* from here, free releases all three */
    int e = mbedtls_x509_crt_parse(&c->chain, T.cert_buf, ws_tls_parse_len(T.cert_buf, cert_len));
    if (e) return ws_tls_fail(e == MBEDTLS_ERR_X509_ALLOC_FAILED ? WS_KOS_TLS_NO_MEMORY : WS_KOS_TLS_BAD_CERTIFICATE, e);
    const mbedtls_x509_crt* leaf = &c->chain;
    if (mbedtls_x509_crt_get_ca_istrue(leaf) ||
        mbedtls_x509_crt_check_key_usage(leaf, MBEDTLS_X509_KU_DIGITAL_SIGNATURE) ||
        mbedtls_x509_crt_check_extended_key_usage(leaf, MBEDTLS_OID_SERVER_AUTH,
                                                  MBEDTLS_OID_SIZE(MBEDTLS_OID_SERVER_AUTH)))
        return ws_tls_fail(WS_KOS_TLS_NOT_SERVER, 0);
    for (const mbedtls_x509_crt* c = leaf; c->next; c = c->next)
        if (c->issuer_raw.len != c->next->subject_raw.len ||
            memcmp(c->issuer_raw.p, c->next->subject_raw.p, c->issuer_raw.len))
            return ws_tls_fail(WS_KOS_TLS_CHAIN_ORDER, 0);
    /* clients match the name in subjectAltName only */
    ws_kos_tls_info* info = &T.info;
    mbedtls_platform_zeroize(info, sizeof *info);
    if (!ws_tls_info(leaf, info)) return ws_tls_fail(WS_KOS_TLS_NO_NAMES, 0);
    /* validity, only with a time the kernel trusts: otherwise a warning */
    int64_t now = 0;
    info->time_trusted = T.source.utc && T.source.utc(T.source.ctx, &now) == WS_OK;
    if (info->time_trusted) {
        info->now = now;
        for (const mbedtls_x509_crt* k = leaf; k; k = k->next) {
            if (now < ws_tls_seconds(&k->valid_from)) return ws_tls_fail(WS_KOS_TLS_NOT_YET_VALID, 0);
            if (now > ws_tls_seconds(&k->valid_to)) return ws_tls_fail(WS_KOS_TLS_EXPIRED, 0);
        }
    }
    e = mbedtls_pk_parse_key(&c->key, T.key_buf, ws_tls_parse_len(T.key_buf, key_len), NULL, 0);
    if (e) return ws_tls_fail(WS_KOS_TLS_BAD_KEY, e);
    if (!ws_tls_key_usable(&c->key)) return ws_tls_fail(WS_KOS_TLS_WEAK_KEY, 0);
    e = mbedtls_pk_check_pair(&leaf->pk, &c->key);
    if (e) return ws_tls_fail(WS_KOS_TLS_KEY_MISMATCH, e);
    e = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT);
    if (e) return ws_tls_fail(WS_KOS_TLS_SETUP_FAILED, e);
    mbedtls_ssl_conf_min_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_tls13_key_exchange_modes(&c->conf, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL);
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_NONE);    /* no client certificates */
    e = mbedtls_ssl_conf_own_cert(&c->conf, &c->chain, &c->key);
    if (e) return ws_tls_fail(e == MBEDTLS_ERR_SSL_ALLOC_FAILED ? WS_KOS_TLS_NO_MEMORY : WS_KOS_TLS_SETUP_FAILED, e);
    return WS_OK;
}

static int32_t ws_tls_psa(void) {
    /* the DRBG seeds from the platform's entropy driver: nothing else */
    if (!T.psa_ready) {
        const psa_status_t st = psa_crypto_init();
        if (st != PSA_SUCCESS) return ws_tls_fail(WS_KOS_TLS_NO_ENTROPY, (int)st);
        T.psa_ready = 1;
    }
    return WS_OK;
}

int32_t ws_kos_tls_describe(const uint8_t* cert, uint32_t len, ws_kos_tls_info* out) {
    if (!cert || !len || len > WS_KOS_TLS_CERT_MAX || !out) return WS_E_INVALID;
#if defined(MBEDTLS_MEMORY_BUFFER_ALLOC_C)
    if (!heap_ready) {
        mbedtls_memory_buffer_alloc_init(heap, sizeof heap);
        heap_ready = 1;
    }
#endif
    int32_t r = ws_tls_psa();
    if (r != WS_OK) return r;
    memcpy(T.cert_buf, cert, len);
    mbedtls_x509_crt chain;
    mbedtls_x509_crt_init(&chain);
    const int e = mbedtls_x509_crt_parse(&chain, T.cert_buf, ws_tls_parse_len(T.cert_buf, len));
    mbedtls_platform_zeroize(T.cert_buf, sizeof T.cert_buf);
    if (e) r = ws_tls_fail(WS_KOS_TLS_BAD_CERTIFICATE, e);
    else {
        memset(out, 0, sizeof *out);
        ws_tls_info(&chain, out);
        int64_t now = 0;
        out->time_trusted = T.source.utc && T.source.utc(T.source.ctx, &now) == WS_OK;
        out->now = out->time_trusted ? now : 0;
    }
    mbedtls_x509_crt_free(&chain);
    return r;
}

static int32_t ws_tls_open_credentials(void* ctx, const char* name, uint32_t length, ws_handle* out) {
    (void)ctx;
    if (!out || !name || !length || length > WS_NAME_MAX) return WS_E_INVALID;
    if (!T.set_up) return ws_tls_fail(WS_KOS_TLS_NOT_SET_UP, 0);
    int slot = -1;                      /* the current set and, while reloading, the next */
    for (int i = 0; i < WS_KOS_TLS_CREDENTIALS && slot < 0; ++i)
        if (!T.creds[i].used) slot = i;
    if (slot < 0) return WS_E_FULL;
    const int32_t ready = ws_tls_psa();
    if (ready != WS_OK) return ready;
    char n[WS_NAME_MAX + 1];
    memcpy(n, name, length);
    n[length] = 0;
    uint32_t cert_len = 0, key_len = 0;
    int32_t r = T.source.load(T.source.ctx, n, T.cert_buf, WS_KOS_TLS_CERT_MAX, &cert_len,
                              T.key_buf, WS_KOS_TLS_KEY_MAX, &key_len);
    if (r == WS_OK && (!cert_len || cert_len > WS_KOS_TLS_CERT_MAX || !key_len || key_len > WS_KOS_TLS_KEY_MAX))
        r = WS_E_INVALID;
    if (r != WS_OK) r = ws_tls_fail(r == WS_E_NOT_FOUND ? WS_KOS_TLS_NO_CREDENTIALS
                                  : r == WS_E_FORBIDDEN ? WS_KOS_TLS_STORE_DENIED : WS_KOS_TLS_BAD_CERTIFICATE, 0);
    else r = ws_tls_load(&T.creds[slot], cert_len, key_len);
    mbedtls_platform_zeroize(T.key_buf, sizeof T.key_buf);
    mbedtls_platform_zeroize(T.cert_buf, sizeof T.cert_buf);
    if (r != WS_OK) {
        ws_tls_cred_free(&T.creds[slot]);     /* only this set: the one in use stays */
        return r;
    }
    T.reason = WS_KOS_TLS_OK;
    T.library_error = 0;
    *out = slot + 1;
    return WS_OK;
}

static ws_tls_cred* ws_tls_cred_at(ws_handle h) {
    if (h < 1 || h > WS_KOS_TLS_CREDENTIALS) return 0;
    ws_tls_cred* c = &T.creds[h - 1];
    return c->used && !c->closed ? c : 0;
}

/* Sessions still using the set keep it until they end */
static int32_t ws_tls_close_credentials(void* ctx, ws_handle h) {
    (void)ctx;
    ws_tls_cred* c = ws_tls_cred_at(h);
    if (!c) return WS_E_INVALID;
    if (ws_tls_cred_sessions((int)(h - 1))) c->closed = 1;
    else ws_tls_cred_free(c);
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
    ws_tls_cred* c = ws_tls_cred_at(credentials);
    if (!out || !c || sock < 0 || !T.net) return WS_E_INVALID;
    for (int i = 0; i < WS_KOS_TLS_SESSIONS; ++i) {
        ws_tls_session* s = &T.sessions[i];
        if (s->used) continue;
        mbedtls_ssl_init(&s->ssl);
        s->used = 1;
        s->sock = sock;
        s->cred = (uint8_t)(credentials - 1);
        const int e = mbedtls_ssl_setup(&s->ssl, &c->conf);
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

uint32_t ws_kos_tls_credentials_open(void) {
    uint32_t n = 0;
    for (int i = 0; i < WS_KOS_TLS_CREDENTIALS; ++i) n += T.creds[i].used;
    return n;
}
const ws_kos_tls_info* ws_kos_tls_last_info(void) { return &T.info; }
int32_t ws_kos_tls_reason(void) { return T.reason; }
int32_t ws_kos_tls_library_error(void) { return T.library_error; }

const char* ws_kos_tls_reason_text(int32_t reason) {
    switch (reason) {
    case WS_KOS_TLS_OK: return "no error";
    case WS_KOS_TLS_NOT_SET_UP: return "TLS is not set up";
    case WS_KOS_TLS_NO_ENTROPY: return "no trusted entropy for TLS";
    case WS_KOS_TLS_NO_CREDENTIALS: return "no such certificate in the store";
    case WS_KOS_TLS_BAD_CERTIFICATE: return "the certificate chain does not parse";
    case WS_KOS_TLS_NOT_SERVER: return "the certificate is not for a TLS server";
    case WS_KOS_TLS_CHAIN_ORDER: return "the chain is not in order (leaf first, each issued by the next)";
    case WS_KOS_TLS_BAD_KEY: return "the private key does not parse (or is encrypted)";
    case WS_KOS_TLS_WEAK_KEY: return "the key type or size is not accepted";
    case WS_KOS_TLS_KEY_MISMATCH: return "the private key does not match the certificate";
    case WS_KOS_TLS_NO_MEMORY: return "the TLS memory is exhausted";
    case WS_KOS_TLS_STORE_DENIED: return "the certificate store refused";
    case WS_KOS_TLS_NO_NAMES: return "the certificate names no host (no DNS name or address in subjectAltName)";
    case WS_KOS_TLS_EXPIRED: return "a certificate of the chain has expired";
    case WS_KOS_TLS_NOT_YET_VALID: return "a certificate of the chain is not valid yet";
    case WS_KOS_TLS_SETUP_FAILED: return "TLS could not be configured";
    default: return "unknown TLS failure";
    }
}

const char* ws_kos_tls_suite(ws_handle h) {
    ws_tls_session* s = ws_tls_at(h);
    return s && s->secure ? mbedtls_ssl_get_ciphersuite(&s->ssl) : "";
}
