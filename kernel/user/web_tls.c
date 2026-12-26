#include "web_tls.h"
#include <mbedtls/error.h>
#include <psa/crypto.h>
#include <string.h>

#define TLS_MAX_CA 16384u
#define TLS_MAX_BUNDLE (256u * 1024u)
#define TLS_MAX_ROOTS 256u
#define TLS_MAX_TIMEOUT_US 30000000u

static int fail(kos_tls_client *c, int e) {
    c->failed = 1;
    c->connected = 0;
    c->error = e;
    return e;
}

/* DNS names use canonical ASCII labels (IDNA conversion is an upstream URL
 * responsibility). Only IPv4 literals are supported by this transport. */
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

/* Canonical dotted decimal: reject ambiguous legacy forms and leading zeros. */
static int ipv4_name(const char *s, unsigned char out[4]) {
    if (!s) return 0;
    for (unsigned n=0;n<4;n++) {
        unsigned value=0,digits=0;
        if (*s<'0'||*s>'9') return 0;
        if (*s=='0' && s[1]>='0' && s[1]<='9') return 0;
        while (*s>='0'&&*s<='9') {
            if (++digits>3) return 0;
            value=value*10u+(unsigned)(*s++-'0');
        }
        if (value>255 || (n==3 ? *s!=0 : *s!='.')) return 0;
        out[n]=(unsigned char)value;
        if(n<3)++s;
    }
    return 1;
}

/* Require the appropriate SAN on the leaf. Mbed TLS checks actual DNS SAN
 * matching including whole-label wildcards. For literals we deliberately
 * omit SNI and check the four address bytes ourselves in this callback.
 * Never clear chain, key-usage or hostname flags from the library. */
static int leaf_identity(const kos_tls_client *c, const mbedtls_x509_crt *crt) {
    for (const mbedtls_x509_sequence *san=&crt->subject_alt_names;san;san=san->next) {
        if (!san->buf.p || !san->buf.len) continue;
        if (c->ip_identity) {
            if (san->buf.tag==(0x80|MBEDTLS_X509_SAN_IP_ADDRESS) &&
                san->buf.len==4 && !memcmp(san->buf.p,c->ipv4,4)) return 1;
        } else if (san->buf.tag==(0x80|MBEDTLS_X509_SAN_DNS_NAME)) return 1;
    }
    return 0;
}

/* KCA1: versioned magic, little-endian count, then count length+DER pairs.
 * KCA2 (tools/mozilla_roots.py) adds after every root a length and its
 * restrictions: tag, length, value entries. Unknown tags reject the bundle.
 * The pinned digest is supplied by the trusted caller, never the network.
 * Failure leaves the client unusable; free releases partially parsed roots. */
static uint32_t le32(const unsigned char *b) {
    return (uint32_t)b[0]|(uint32_t)b[1]<<8|(uint32_t)b[2]<<16|(uint32_t)b[3]<<24;
}
static const mbedtls_x509_crt *append_root(mbedtls_x509_crt *chain,const unsigned char *data,
                                           size_t len,int *error) {
    int e=mbedtls_x509_crt_parse_der(chain,data,len);
    if(e) {*error=e;return NULL;}
    const mbedtls_x509_crt *root=chain;
    while(root->next) root=root->next;
    if(root->raw.len!=len || !mbedtls_x509_crt_get_ca_istrue(root) ||
       mbedtls_x509_crt_check_key_usage(root,MBEDTLS_X509_KU_KEY_CERT_SIGN) ||
       root->subject_raw.len!=root->issuer_raw.len ||
       memcmp(root->subject_raw.p,root->issuer_raw.p,root->subject_raw.len)) {
        *error=MBEDTLS_ERR_X509_INVALID_FORMAT;
        return NULL;
    }
    *error=0;
    return root;
}
static int digits(const unsigned char *p,unsigned n,int lo,int hi,int *out) {
    int v=0;
    for(unsigned i=0;i<n;i++) {
        if(p[i]<'0'||p[i]>'9') return 0;
        v=v*10+(p[i]-'0');
    }
    *out=v;
    return v>=lo && v<=hi;
}
/* UTCTime YYMMDDHHMMSSZ, years 50-99 being 19xx (RFC 5280) */
static int utctime(const unsigned char *p,unsigned len,mbedtls_x509_time *t) {
    int yy;
    if(len!=13||p[12]!='Z'||!digits(p,2,0,99,&yy)||!digits(p+2,2,1,12,&t->mon)||
       !digits(p+4,2,1,31,&t->day)||!digits(p+6,2,0,23,&t->hour)||
       !digits(p+8,2,0,59,&t->min)||!digits(p+10,2,0,59,&t->sec)) return 0;
    t->year=yy<50?2000+yy:1900+yy;
    return 1;
}
static int dns_subtree(const unsigned char *p,unsigned len) {
    if(!len||len>63) return 0;
    for(unsigned i=0;i<len;i++) {
        unsigned char ch=p[i];
        if(!((ch>='a'&&ch<='z')||(ch>='0'&&ch<='9')||ch=='-'||ch=='.')) return 0;
    }
    return 1;
}
static int add_policy(kos_tls_client *c,const mbedtls_x509_crt *root,
                      const unsigned char *p,size_t len) {
    kos_tls_root_policy rule;
    memset(&rule,0,sizeof(rule));
    rule.root=root;
    for(size_t pos=0;pos<len;) {
        if(len-pos<2||p[pos+1]>len-pos-2) return MBEDTLS_ERR_X509_INVALID_FORMAT;
        unsigned tag=p[pos],size=p[pos+1];
        const unsigned char *v=p+pos+2;
        if(tag==1) {
            if(rule.has_distrust||!utctime(v,size,&rule.distrust_after)) return MBEDTLS_ERR_X509_INVALID_FORMAT;
            rule.has_distrust=1;
        } else if(tag==2) {
            if(!dns_subtree(v,size)||rule.permitted_len+size+1>KOS_TLS_MAX_PERMITTED)
                return MBEDTLS_ERR_X509_INVALID_FORMAT;
            memcpy(rule.permitted+rule.permitted_len,v,size);
            rule.permitted_len+=size+1;          /* the NUL is already there */
        } else return MBEDTLS_ERR_X509_INVALID_FORMAT;
        pos+=2+size;
    }
    if(!len) return 0;
    if(c->policy_count==KOS_TLS_MAX_POLICIES) return MBEDTLS_ERR_X509_INVALID_FORMAT;
    c->policy[c->policy_count++]=rule;
    return 0;
}
static int load_bundle(kos_tls_client *c,const unsigned char *data,size_t len,
                       const unsigned char approved[32]) {
    unsigned char digest[32];
    size_t written=0;
    unsigned v2=len>=4 && !memcmp(data,"KCA2",4);
    if (!approved || len<8 || len>TLS_MAX_BUNDLE || (memcmp(data,"KCA1",4) && !v2) ||
        psa_hash_compute(PSA_ALG_SHA_256,data,len,digest,sizeof(digest),&written)!=PSA_SUCCESS ||
        written!=32 || memcmp(digest,approved,32)) return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
    uint32_t count=le32(data+4);
    if(!count||count>TLS_MAX_ROOTS) return MBEDTLS_ERR_X509_INVALID_FORMAT;
    size_t pos=8;
    for(uint32_t n=0;n<count;n++) {
        if(len-pos<4) return MBEDTLS_ERR_X509_INVALID_FORMAT;
        uint32_t size=le32(data+pos);pos+=4;
        if(!size||size>TLS_MAX_CA||size>len-pos) return MBEDTLS_ERR_X509_INVALID_FORMAT;
        int e;
        const mbedtls_x509_crt *root=append_root(&c->trust,data+pos,size,&e);
        if(!root) return e;
        pos+=size;
        if(v2) {
            if(len-pos<4) return MBEDTLS_ERR_X509_INVALID_FORMAT;
            uint32_t rules=le32(data+pos);pos+=4;
            if(rules>256||rules>len-pos) return MBEDTLS_ERR_X509_INVALID_FORMAT;
            e=add_policy(c,root,data+pos,rules);
            if(e) return e;
            pos+=rules;
        }
    }
    return pos==len?0:MBEDTLS_ERR_X509_INVALID_FORMAT;
}

/* A DNS SAN within a permitted subtree: ".tr" covers any name under tr,
 * "example.org" that name and the names under it. ASCII, case ignored. */
static unsigned char lower(unsigned char ch) {
    return ch>='A'&&ch<='Z'?(unsigned char)(ch+32):ch;
}
static int ends_with(const unsigned char *name,size_t len,const char *suffix,size_t n) {
    if(n>len) return 0;
    for(size_t i=0;i<n;i++)
        if(lower(name[len-n+i])!=(unsigned char)suffix[i]) return 0;
    return 1;
}
static int permitted(const kos_tls_root_policy *rule,const unsigned char *name,size_t len) {
    for(unsigned pos=0;pos<rule->permitted_len;) {
        const char *sub=rule->permitted+pos;
        size_t n=strlen(sub);
        pos+=(unsigned)n+1;
        if(sub[0]=='.') {
            if(len>n && ends_with(name,len,sub,n)) return 1;
        } else if(ends_with(name,len,sub,n) && (len==n || name[len-n-1]=='.')) return 1;
    }
    return 0;
}
/* Mozilla's rules for the root the chain ended at, on the leaf (NSS: the
 * distrust date is compared with the leaf's notBefore). */
static uint32_t root_policy(const kos_tls_client *c,const mbedtls_x509_crt *leaf) {
    const kos_tls_root_policy *rule=c->anchor;
    uint32_t flags=0;
    if(!rule) return 0;
    if(rule->has_distrust && mbedtls_x509_time_cmp(&leaf->valid_from,&rule->distrust_after)>0)
        flags|=KOS_TLS_BADCERT_DISTRUSTED;
    if(rule->permitted_len)
        for(const mbedtls_x509_sequence *san=&leaf->subject_alt_names;san;san=san->next)
            if(san->buf.p && san->buf.tag==(0x80|MBEDTLS_X509_SAN_DNS_NAME) &&
               !permitted(rule,san->buf.p,san->buf.len)) {
                flags|=KOS_TLS_BADCERT_NAME_CONSTRAINT;
                break;
            }
    return flags;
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
    kos_tls_client *c = ctx;
    if(!c->anchor_seen) {                     /* the top of the chain comes first */
        c->anchor_seen=1;
        for(unsigned n=0;n<c->policy_count;n++)
            if(c->policy[n].root==crt) c->anchor=&c->policy[n];
    }
    if(depth==0) {
        c->seen_leaf=1;
        if(!leaf_identity(c,crt)) *flags |= MBEDTLS_X509_BADCERT_CN_MISMATCH;
        *flags |= root_policy(c,crt);
    }
    mbedtls_x509_time lo, hi;
    /* Never clear the library's existing chain/name/key-usage failure flags.
     * Check the entire trusted UTC uncertainty interval for every cert. */
    if (c->inspect && c->no_time) {           /* dates not checked: reported as such */
        if (c->chain) c->chain(c->chain_context, crt, depth, *flags);
        return 0;
    }
    if (!interval(c, &lo, &hi)) {
        *flags |= MBEDTLS_X509_BADCERT_OTHER;
        if (c->inspect && c->chain) c->chain(c->chain_context, crt, depth, *flags);
        return 0;
    }
    if (mbedtls_x509_time_cmp(&crt->valid_from, &lo) > 0) *flags |= MBEDTLS_X509_BADCERT_FUTURE;
    if (mbedtls_x509_time_cmp(&crt->valid_to, &hi) < 0) *flags |= MBEDTLS_X509_BADCERT_EXPIRED;
    if (!c->seen_certificates || mbedtls_x509_time_cmp(&crt->valid_from,&c->valid_from_max)>0)
        c->valid_from_max=crt->valid_from;
    if (!c->seen_certificates || mbedtls_x509_time_cmp(&crt->valid_to,&c->valid_to_min)<0)
        c->valid_to_min=crt->valid_to;
    c->seen_certificates=1;
    if (c->inspect && c->chain) c->chain(c->chain_context, crt, depth, *flags);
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

static int begin(kos_tls_client *c, const kos_tls_io *io, const char *hostname,
                  const unsigned char *ca, size_t ca_len,const unsigned char *approved, uint64_t timeout_us,
                  void (*chain)(void *, const mbedtls_x509_crt *, int, uint32_t), void *chain_context,
                  unsigned inspect) {
    uint64_t now = 0;
    mbedtls_x509_time lo, hi;
    if (!c) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    memset(c, 0, sizeof(*c));
    c->inspect = inspect;
    c->chain = chain;
    c->chain_context = chain_context;
    c->ip_identity=(unsigned)ipv4_name(hostname,c->ipv4);
    if (!io || !io->send || !io->recv || !io->now_us || !io->utc || !io->cancelled ||
        (!c->ip_identity && !dns_name(hostname)) || !ca || !ca_len ||
        ca_len > (approved?TLS_MAX_BUNDLE:TLS_MAX_CA) ||
        !timeout_us || timeout_us > TLS_MAX_TIMEOUT_US)
        return fail(c, MBEDTLS_ERR_SSL_BAD_INPUT_DATA);
    c->io = *io;
    if (!interval(c, &lo, &hi)) {
        if (!inspect) return fail(c, MBEDTLS_ERR_X509_CERT_VERIFY_FAILED);
        c->no_time = 1;
    }
    if (io->now_us(io->context, &now) || now > UINT64_MAX - timeout_us)
        return fail(c, MBEDTLS_ERR_SSL_TIMEOUT);
    c->deadline = now + timeout_us;
    c->last_now = now;
    mbedtls_ssl_init(&c->ssl);
    mbedtls_ssl_config_init(&c->config);
    mbedtls_x509_crt_init(&c->trust);
    c->initialized = 1;
    int e = 0;
    if (approved) e = load_bundle(c,ca,ca_len,approved);
    else append_root(&c->trust, ca, ca_len, &e);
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
    /* Inspection completes the handshake whatever the verdict, and keeps it */
    mbedtls_ssl_conf_authmode(&c->config, inspect ? MBEDTLS_SSL_VERIFY_OPTIONAL : MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&c->config, &c->trust, NULL);
    mbedtls_ssl_conf_verify(&c->config, verify, c);
    e = mbedtls_ssl_setup(&c->ssl, &c->config);
    if (!e) e = mbedtls_ssl_set_hostname(&c->ssl, c->ip_identity ? NULL : hostname);
    if (e) return fail(c, e);
    mbedtls_ssl_set_bio(&c->ssl, c, send_bio, recv_bio, NULL);
    return 0;
}
int kos_tls_begin(kos_tls_client *c,const kos_tls_io *io,const char *identity,
                  const unsigned char *ca,size_t len,uint64_t timeout) {
    return begin(c,io,identity,ca,len,NULL,timeout,NULL,NULL,0);
}
int kos_tls_begin_bundle(kos_tls_client *c,const kos_tls_io *io,const char *identity,
                         const unsigned char *bundle,size_t len,const unsigned char approved[32],
                         uint64_t timeout) {
    if(!approved) {
        if(c) {memset(c,0,sizeof(*c));return fail(c,MBEDTLS_ERR_SSL_BAD_INPUT_DATA);}
        return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    }
    return begin(c,io,identity,bundle,len,approved,timeout,NULL,NULL,0);
}
int kos_tls_begin_inspect(kos_tls_client *c,const kos_tls_io *io,const char *identity,
                          const unsigned char *bundle,size_t len,const unsigned char approved[32],
                          uint64_t timeout,
                          void (*chain)(void *, const mbedtls_x509_crt *, int, uint32_t),
                          void *chain_context) {
    if(!approved) {
        if(c) {memset(c,0,sizeof(*c));return fail(c,MBEDTLS_ERR_SSL_BAD_INPUT_DATA);}
        return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
    }
    return begin(c,io,identity,bundle,len,approved,timeout,chain,chain_context,1);
}
const mbedtls_x509_time *kos_tls_distrust_after(const kos_tls_client *c) {
    return c && c->anchor && c->anchor->has_distrust ? &c->anchor->distrust_after : NULL;
}
uint32_t kos_tls_verify_flags(const kos_tls_client *c) {
    if (!c || !c->initialized) return 0xffffffffu;
    return mbedtls_ssl_get_verify_result(&c->ssl);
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
    if (c->inspect) {                         /* the verdict is the caller's to show */
        if (mbedtls_ssl_get_version_number(&c->ssl) != MBEDTLS_SSL_VERSION_TLS1_3)
            return fail(c,MBEDTLS_ERR_SSL_BAD_PROTOCOL_VERSION);
        c->connected = 1;
        return 0;
    }
    mbedtls_x509_time lo, hi;
    if (mbedtls_ssl_get_verify_result(&c->ssl) ||
        mbedtls_ssl_get_version_number(&c->ssl) != MBEDTLS_SSL_VERSION_TLS1_3 ||
        !c->seen_certificates || !c->seen_leaf || !interval(c, &lo, &hi) ||
        mbedtls_x509_time_cmp(&c->valid_from_max,&lo)>0 ||
        mbedtls_x509_time_cmp(&c->valid_to_min,&hi)<0)
        return fail(c,MBEDTLS_ERR_X509_CERT_VERIFY_FAILED);
    c->connected = 1;
    return 0;
}
int kos_tls_read(kos_tls_client *c,unsigned char *out,size_t len) {
    if (!c || !c->connected || c->closing || c->inspect || !out || !len) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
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
    if (!c || !c->connected || c->closing || c->inspect || !in || !len) return MBEDTLS_ERR_SSL_BAD_INPUT_DATA;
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
