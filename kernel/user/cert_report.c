/* A host's TLS certificate for ipinfo (cert_report.h) */
#include "cert_report.h"
#include "web_tls.h"
#include <mbedtls/x509.h>
#include <string.h>

void cert_report_init(cert_report *r) { memset(r, 0, sizeof *r); }

static void put(char *out, size_t size, size_t *n, const char *s, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (*n + 1 >= size) {
            if (size > 1) out[size - 2] = '+';
            return;
        }
        const unsigned char c = (unsigned char)s[i];
        out[(*n)++] = c < 0x20 || c > 0x7e ? '?' : (char)c;
    }
    out[*n] = 0;
}

/* A distinguished name as "C=US, O=Example, CN=example.com": the usual
   attributes by name, others as their dotted OID's last arc. Without
   mbedtls_x509_dn_gets, whose snprintf KOs's freestanding build lacks. */
static void dn_text(const mbedtls_x509_name *dn, char *out, size_t size) {
    static const struct { unsigned char oid[9]; unsigned char len; const char *name; } names[] = {
        {{0x55, 0x04, 0x03}, 3, "CN"}, {{0x55, 0x04, 0x06}, 3, "C"}, {{0x55, 0x04, 0x0a}, 3, "O"},
        {{0x55, 0x04, 0x0b}, 3, "OU"}, {{0x55, 0x04, 0x07}, 3, "L"}, {{0x55, 0x04, 0x08}, 3, "ST"},
        {{0x55, 0x04, 0x05}, 3, "serialNumber"}, {{0x55, 0x04, 0x61}, 3, "organizationIdentifier"},
        {{0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x09, 0x01}, 9, "emailAddress"},
    };
    size_t n = 0;
    out[0] = 0;
    for (; dn; dn = dn->next) {
        if (!dn->oid.p || !dn->val.p) continue;
        const char *name = "?";
        for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i)
            if (dn->oid.len == names[i].len && !memcmp(dn->oid.p, names[i].oid, names[i].len)) name = names[i].name;
        if (n) put(out, size, &n, ", ", 2);
        put(out, size, &n, name, strlen(name));
        put(out, size, &n, "=", 1);
        if (dn->val.tag == MBEDTLS_ASN1_BMP_STRING) {          /* UCS-2: its ASCII part */
            for (size_t i = 1; i < dn->val.len; i += 2) put(out, size, &n, (const char *)dn->val.p + i, 1);
        } else {
            put(out, size, &n, (const char *)dn->val.p, dn->val.len);
        }
    }
}

static void serial_text(const mbedtls_x509_buf *serial, char *out, size_t size) {
    static const char hex[] = "0123456789ABCDEF";
    size_t n = 0, i = 0;
    out[0] = 0;
    while (i + 1 < serial->len && !serial->p[i]) ++i;          /* the sign byte */
    for (; i < serial->len; ++i) {
        const char b[3] = {hex[serial->p[i] >> 4], hex[serial->p[i] & 15], ':'};
        put(out, size, &n, b, i + 1 < serial->len ? 3 : 2);
    }
}

static uint64_t seconds(const mbedtls_x509_time *t) {
    if (t->year < 1970 || t->year > 2099 || t->mon < 1 || t->mon > 12 || t->day < 1 || t->day > 31) return 0;
    /* days from civil (H. Hinnant) */
    const unsigned y = (unsigned)t->year - (t->mon <= 2);
    const unsigned era = y / 400, yoe = y - era * 400;
    const unsigned m = (unsigned)t->mon;
    const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + (unsigned)t->day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const uint64_t days = (uint64_t)era * 146097 + doe - 719468;
    return days * 86400 + (uint64_t)t->hour * 3600 + (uint64_t)t->min * 60 + (uint64_t)t->sec;
}

static void when(const mbedtls_x509_time *t, char out[24]) {
    char *p = out;
    const int v[6] = {t->year, t->mon, t->day, t->hour, t->min, t->sec};
    const int width[6] = {4, 2, 2, 2, 2, 2};
    const char sep[6] = {'-', '-', ' ', ':', ':', 0};
    for (int i = 0; i < 6; ++i) {
        int x = v[i] < 0 ? 0 : v[i];
        for (int d = width[i] - 1; d >= 0; --d) { p[d] = (char)('0' + x % 10); x /= 10; }
        p += width[i];
        if (sep[i]) *p++ = sep[i];
    }
    memcpy(p, " UTC", 5);
}

void cert_time_text(const mbedtls_x509_time *t, char out[24]) { when(t, out); }

static void key_text(const mbedtls_x509_crt *crt, char out[32]) {
    const size_t bits = mbedtls_pk_get_bitlen(&crt->pk);
    const char *kind = bits == 256 ? "EC P-256" : bits == 384 ? "EC P-384" : bits == 521 ? "EC P-521" : "RSA";
    size_t n = 0;
    put(out, 32, &n, kind, strlen(kind));
    if (bits && bits != 256 && bits != 384 && bits != 521) {
        char digits[12];
        size_t k = 0, v = bits;
        do { digits[k++] = (char)('0' + v % 10); v /= 10; } while (v && k < sizeof digits);
        put(out, 32, &n, " ", 1);
        while (k) put(out, 32, &n, &digits[--k], 1);
        put(out, 32, &n, " bits", 5);
    }
}

static void sans(cert_report *r, const mbedtls_x509_crt *crt) {
    size_t n = 0;
    r->san[0] = 0;
    r->san_count = 0;
    for (const mbedtls_x509_sequence *s = &crt->subject_alt_names; s; s = s->next) {
        if (!s->buf.p || !s->buf.len) continue;
        if (s->buf.tag == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_X509_SAN_DNS_NAME)) {
            if (n) put(r->san, sizeof r->san, &n, ", ", 2);
            put(r->san, sizeof r->san, &n, (const char *)s->buf.p, s->buf.len);
            ++r->san_count;
        } else if (s->buf.tag == (MBEDTLS_ASN1_CONTEXT_SPECIFIC | MBEDTLS_X509_SAN_IP_ADDRESS) && s->buf.len == 4) {
            char ip[20];
            size_t k = 0;
            memcpy(ip, "IP ", 3);
            k = 3;
            for (int i = 0; i < 4; ++i) {
                const unsigned v = s->buf.p[i];
                if (v >= 100) ip[k++] = (char)('0' + v / 100);
                if (v >= 10) ip[k++] = (char)('0' + v / 10 % 10);
                ip[k++] = (char)('0' + v % 10);
                if (i < 3) ip[k++] = '.';
            }
            if (n) put(r->san, sizeof r->san, &n, ", ", 2);
            put(r->san, sizeof r->san, &n, ip, k);
            ++r->san_count;
        }
    }
}

void cert_report_add(void *report, const mbedtls_x509_crt *crt, int depth, uint32_t flags) {
    cert_report *r = report;
    if (!crt || depth < 0) return;
    if (depth >= CERT_CHAIN) { ++r->dropped; return; }
    cert_entry *e = &r->chain[depth];
    memset(e, 0, sizeof *e);
    dn_text(&crt->subject, e->subject, sizeof e->subject);
    dn_text(&crt->issuer, e->issuer, sizeof e->issuer);
    serial_text(&crt->serial, e->serial, sizeof e->serial);
    when(&crt->valid_from, e->from);
    when(&crt->valid_to, e->to);
    e->from_s = seconds(&crt->valid_from);
    e->to_s = seconds(&crt->valid_to);
    key_text(crt, e->key);
    e->flags = flags;
    e->ca = mbedtls_x509_crt_get_ca_istrue(crt);
    e->self_signed = crt->subject_raw.len == crt->issuer_raw.len &&
                     !memcmp(crt->subject_raw.p, crt->issuer_raw.p, crt->subject_raw.len);
    e->bundled_root = e->self_signed && depth > 0 && !(flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED);
    if ((unsigned)depth + 1 > r->count) r->count = (unsigned)depth + 1;
    if (depth == 0) sans(r, crt);
}

const char *cert_verdict(uint32_t flags, int no_time, int rtc_only) {
    if (flags) return "NOT VALID: ";
    if (no_time) return "NOT VERIFIED: dates not checked";
    if (rtc_only) return "PROVISIONAL: RTC only (TLS time not verified)";
    return "valid";
}

void cert_flags_text(uint32_t flags, char *out, size_t size) {
    static const struct { uint32_t bit; const char *text; } reasons[] = {
        {MBEDTLS_X509_BADCERT_EXPIRED, "expired"},
        {MBEDTLS_X509_BADCERT_FUTURE, "not yet valid"},
        {MBEDTLS_X509_BADCERT_CN_MISMATCH, "the name is not among its names"},
        {MBEDTLS_X509_BADCERT_NOT_TRUSTED, "not issued by a trusted root (self-signed or unknown CA)"},
        {KOS_TLS_BADCERT_DISTRUSTED, "issued after Mozilla stopped trusting its root"},
        {KOS_TLS_BADCERT_NAME_CONSTRAINT, "a name its root may not certify"},
        {MBEDTLS_X509_BADCERT_REVOKED, "revoked"},
        {MBEDTLS_X509_BADCERT_KEY_USAGE, "key usage does not allow it"},
        {MBEDTLS_X509_BADCERT_EXT_KEY_USAGE, "not for TLS servers"},
        {MBEDTLS_X509_BADCERT_NS_CERT_TYPE, "wrong certificate type"},
        {MBEDTLS_X509_BADCERT_BAD_MD, "weak signature hash"},
        {MBEDTLS_X509_BADCERT_BAD_PK, "unacceptable key type"},
        {MBEDTLS_X509_BADCERT_BAD_KEY, "key too small"},
        {MBEDTLS_X509_BADCERT_MISSING, "no certificate"},
        {MBEDTLS_X509_BADCERT_SKIP_VERIFY, "not verified"},
        {MBEDTLS_X509_BADCERT_OTHER, "no usable time to check the dates"},
    };
    size_t n = 0;
    uint32_t known = 0;
    if (!size) return;
    out[0] = 0;
    for (size_t i = 0; i < sizeof reasons / sizeof reasons[0]; ++i) {
        known |= reasons[i].bit;
        if (!(flags & reasons[i].bit)) continue;
        if (n) put(out, size, &n, ", ", 2);
        put(out, size, &n, reasons[i].text, strlen(reasons[i].text));
    }
    if (flags & ~known) {
        if (n) put(out, size, &n, ", ", 2);
        put(out, size, &n, "other failure", 13);
    }
}

long cert_days_left(uint64_t now, uint64_t until) {
    if (until >= now) return (long)((until - now) / 86400u);
    return -(long)((now - until + 86399u) / 86400u);
}
