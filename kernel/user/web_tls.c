#include "web_tls.h"
#include <mbedtls/error.h>
#include <string.h>

#define TLS_MAX_CA 16384u
#define TLS_MAX_TIMEOUT_US 30000000u

static int fail(kos_tls_client *c, int e) {
    c->failed = 1;
    c->connected = 0;
    c->error = e;
    return e;
}

/* DNS A names only. Do not silently interpret an IP literal as a DNS name;
 * strict SAN/IP and the general CA bundle are tracked separately in #168. */
static int dns_name(const char *s) {
    if (!s || !*s) return 0;
    unsigned len = 0, label = 0, alpha = 0, any_alpha = 0;
    unsigned char prev = 0;
    for (; *s; ++s) {
        unsigned char ch = (unsigned char)*s;
        if (++len > 253) return 0;
        if (ch == '.') {
            if (!label || prev == '-') return 0;
            label = 0; alpha = 0;
        } else {
            int letter = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
            if (!letter && !(ch >= '0' && ch <= '9') && ch != '-') return 0;
            if ((!label && ch == '-') || ++label > 63) return 0;
            if (letter) alpha = any_alpha = 1;
        }
        prev = ch;
    }
    return label && prev != '-' && alpha && any_alpha;
}

/* Convert only the UTC range authorized by the KOs clock policy. */
static int leap(int year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}
static int civil(uint64_t sec, mbedtls_x509_time *out) {
    static const unsigned days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (sec < UINT64_C(1577836800) || sec >= UINT64_C(4102444800)) return -1;
    uint32_t day = (uint32_t)(sec / 86400u);
    unsigned tm = (unsigned)(sec % 86400u);
    int year = 1970, mon = 0;
    while (day >= (unsigned)(365 + leap(year))) day -= (unsigned)(365 + leap(year++));
    for (; mon < 12; ++mon) {
        unsigned n = days[mon] + (mon == 1 && leap(year));
        if (day < n) break;
        day -= n;
    }
    if (mon == 12) return -1;
    *out = (mbedtls_x509_time){year, mon+1, (int)day+1,
                              (int)(tm/3600u), (int)(tm/60u%60u), (int)(tm%60u)};
    return 0;
}

static int interval(kos_tls_client *c, mbedtls_x509_time *lo, mbedtls_x509_time *hi) {
    uint64_t earliest = 0, latest = 0;
    return c->io.utc(c->io.context, &earliest, &latest) == 0 &&
           earliest <= latest && civil(earliest, lo) == 0 && civil(latest, hi) == 0;
}

static int verify(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags) {
    (void)depth;
    kos_tls_client *c = ctx;
    mbedtls_x509_time lo, hi;
    /* Never clear the library's existing chain/name/key-usage failure flags.
     * Check the entire trusted UTC uncertainty interval for every cert. */
    if (!interval(c, &lo, &hi)) {
        *flags |= MBEDTLS_X509_BADCERT_OTHER;
        return 0;
    }
    if (mbedtls_x509_time_cmp(&crt->valid_from, &lo) > 0) *flags |= MBEDTLS_X509_BADCERT_FUTURE;
    if (mbedtls_x509_time_cmp(&crt->valid_to, &hi) < 0) *flags |= MBEDTLS_X509_BADCERT_EXPIRED;
    if (!c->seen_certificates || mbedtls_x509_time_cmp(&crt->valid_from,&c->valid_from_max)>0)
        c->valid_from_max=crt->valid_from;
    if (!c->seen_certificates || mbedtls_x509_time_cmp(&crt->valid_to,&c->valid_to_min)<0)
        c->valid_to_min=crt->valid_to;
    c->seen_certificates=1;
    return 0;
}

static int live(kos_tls_client *c) {
    uint64_t now = 0;
    if (c->io.cancelled(c->io.context)) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    if (c->io.now_us(c->io.context, &now) || now < c->last_now || now >= c->deadline)
        return MBEDTLS_ERR_SSL_TIMEOUT;
    c->last_now = now;
    return 0;
}
static int send_bio(void *ctx, const unsigned char *buf, size_t len) {
    kos_tls_client *c = ctx;
    int e = live(c);
    return e ? e : c->io.send(c->io.context, buf, len);
}
static int recv_bio(void *ctx, unsigned char *buf, size_t len) {
    kos_tls_client *c = ctx;
    int e = live(c);
    return e ? e : c->io.recv(c->io.context, buf, len);
}

int kos_tls_begin(kos_tls_client *c, const kos_tls_io *io, const char *hostname,
                  const unsigned char *ca, size_t ca_len, uint64_t timeout_us) {
    uint64_t now = 0;
    mbedtls_x509_time lo, hi;
    if (!c) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    memset(c, 0, sizeof(*c));
    if (!io || !io->send || !io->recv || !io->now_us || !io->utc || !io->cancelled ||
        !dns_name(hostname) || !ca || !ca_len || ca_len > TLS_MAX_CA ||
        !timeout_us || timeout_us > TLS_MAX_TIMEOUT_US)
        return fail(c, MBEDTLS_ERR_SSL_BAD_INPUT_DATA);
    c->io = *io;
    if (!interval(c, &lo, &hi)) return fail(c, MBEDTLS_ERR_X509_CERT_VERIFY_FAILED);
    if (io->now_us(io->context, &now) || now > UINT64_MAX - timeout_us)
        return fail(c, MBEDTLS_ERR_SSL_TIMEOUT);
    c->deadline = now + timeout_us;
    c->last_now = now;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->config);
    mbedtls_x509_crt_init(&c->trust);
    c->initialized = 1;
    int e = mbedtls_x509_crt_parse_der(&c->trust, ca, ca_len);
    if (e) return fail(c, e);
    e = mbedtls_ssl_config_defaults(&c->config, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
    if (e) return fail(c, e);
    mbedtls_ssl_conf_min_tls_version(&c->config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&c->config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_tls13_key_exchange_modes(&c->config, MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL);
#if defined(MBEDTLS_SSL_SESSION_TICKETS)
    mbedtls_ssl_conf_session_tickets(&c->config, MBEDTLS_SSL_SESSION_TICKETS_DISABLED);
#endif
#if defined(MBEDTLS_SSL_EARLY_DATA)
    mbedtls_ssl_conf_early_data(&c->config, MBEDTLS_SSL_EARLY_DATA_DISABLED);
#endif
    mbedtls_ssl_conf_authmode(&c->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->config, &c->trust, NULL);
    mbedtls_ssl_conf_verify(&c->config, verify, c);
    e = mbedtls_ssl_setup(&c->ssl, &c->config);
    if (!e) e = mbedtls_ssl_set_hostname(&c->ssl, hostname);
    if (e) return fail(c, e);
    mbedtls_ssl_set_bio(&c->ssl, c, send_bio, recv_bio, NULL);
    return 0;
}
static int result(kos_tls_client *c,int e) {
    if (e < 0 && e != MBEDTLS_ERR_SSL_WANT_READ && e != MBEDTLS_ERR_SSL_WANT_WRITE)
        return fail(c,e);
    return e;
}
int kos_tls_step(kos_tls_client *c) {
    if (!c || !c->initialized || c->failed || c->connected) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    int e = live(c);
    if (!e) e = mbedtls_ssl_handshake(&c->ssl);
    if (e) return result(c,e);
    mbedtls_x509_time lo, hi;
    if (mbedtls_ssl_get_verify_result(&c->ssl) ||
        mbedtls_ssl_get_version_number(&c->ssl) != MBEDTLS_SSL_VERSION_TLS1_3 ||
        !c->seen_certificates || !interval(c, &lo, &hi) ||
        mbedtls_x509_time_cmp(&c->valid_from_max,&lo)>0 ||
        mbedtls_x509_time_cmp(&c->valid_to_min,&hi)<0)
        return fail(c,MBEDTLS_ERR_X509_CERT_VERIFY_FAILED);
    c->connected = 1;
    return 0;
}
int kos_tls_read(kos_tls_client *c,unsigned char *out,size_t len) {
    if (!c || !c->connected || c->closing || !out || !len) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    int e = live(c);
    if (!e) e = mbedtls_ssl_read(&c->ssl,out,len);
#if defined(MBEDTLS_SSL_SESSION_TICKETS)
    /* A peer can send a post-handshake ticket even when resumption is
       disabled locally. Never retain it; allow the caller to poll again. */
    if (e == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        return MBEDTLS_ERR_SSL_WANT_READ;
#endif
    if (!e) return fail(c,MBEDTLS_ERR_SSL_CONN_EOF);
    return result(c,e);
}
int kos_tls_write(kos_tls_client *c,const unsigned char *in,size_t len) {
    if (!c || !c->connected || c->closing || !in || !len) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    int e = live(c);
    return result(c,e ? e : mbedtls_ssl_write(&c->ssl,in,len));
}
int kos_tls_notify_close(kos_tls_client *c) {
    if (!c || !c->connected) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    int e = live(c);
    if (e) return fail(c,e);
    if (!c->closing) {
        e = mbedtls_ssl_close_notify(&c->ssl);
        if (e) return result(c,e);
        c->closing = 1;
    }
    unsigned char unused;
    e = mbedtls_ssl_read(&c->ssl,&unused,1);
    if (e == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        c->connected = 0;
        return 0;
    }
#if defined(MBEDTLS_SSL_SESSION_TICKETS)
    if (e == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        return MBEDTLS_ERR_SSL_WANT_READ;
#endif
    if (e >= 0) return fail(c,MBEDTLS_ERR_SSL_CONN_EOF);
    return result(c,e);
}
void kos_tls_free(kos_tls_client *c) {
    if (!c) return;
    if (c->initialized) {
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->config);
        mbedtls_x509_crt_free(&c->trust);
    }
    memset(c,0,sizeof(*c));
}
