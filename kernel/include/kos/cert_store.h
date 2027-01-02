/* The protected certificate store (#620, kernel/docs/webserver-certstore.md).
 *
 * The kernel keeps each TLS credential (a certificate chain and its private
 * key) as one record in /etc/tls, a folder no Ring 3 program may open, list
 * or change, root included. Only /bin/webserver.uelf reaches it, through
 * KOS_SC_CERT_STORE, and only for what the trusted shell saw the
 * administrator type:
 *
 *   webserver cert import NAME CRT KEY   stage + commit (or abort) of NAME
 *   webserver cert remove NAME           remove NAME
 *   webserver cert list                  names, and each one's public chain
 *   webserver serve ... --https [--cert NAME]
 *                                        read NAME whole (the key too),
 *                                        and its checksum (reload)
 *
 * The program checks the X.509 side with Mbed TLS before it commits. The
 * kernel checks the record's shape and checksum, and replaces a record
 * atomically: NAME.new is written and read back, the old record becomes
 * NAME.old, NAME.new becomes NAME.kcs, then NAME.old goes; a failure puts
 * the old record back, and a read finds NAME.old if a crash came between.
 *
 * KOS_SC_CERT_STORE: a = kos_cert_request_t*, b = sizeof, c = 0. */
#ifndef KOS_CERT_STORE_H
#define KOS_CERT_STORE_H

#include <kos/user_syscall.h>

#define KOS_CERT_NAME_MAX      16      /* [a-z0-9_-], 1..16 */
#define KOS_CERT_CHAIN_MAX     16384
#define KOS_CERT_KEY_MAX       8192
#define KOS_CERT_CHUNK         2048    /* bytes per STAGE or READ */

enum kos_cert_op {
    KOS_CERT_STAGE  = 1,  /* bytes [offset, offset+length) of NAME's new record; offset 0 starts it */
    KOS_CERT_COMMIT = 2,  /* check the staged record and make it NAME */
    KOS_CERT_ABORT  = 3,  /* drop the staged record */
    KOS_CERT_READ   = 4,  /* bytes of NAME's record; total = its size */
    KOS_CERT_CHAIN  = 5,  /* the same, but only the head and the chain: never the key */
    KOS_CERT_REMOVE = 6,
    KOS_CERT_LIST   = 7,  /* offset = index: name of the index-th record, or E_NOT_FOUND */
    KOS_CERT_STATUS = 8,  /* total = NAME's checksum: it changes when NAME is replaced */
};

typedef struct kos_cert_request {
    uint32_t op;
    char     name[20];    /* NUL-terminated */
    uint32_t offset;
    uint32_t length;      /* at most KOS_CERT_CHUNK */
    uint32_t buffer;      /* the caller's bytes */
    uint32_t total;       /* out */
} kos_cert_request_t;

/* One record: this head, then cert_len bytes of chain (PEM with its NUL,
 * or DER), then key_len bytes of key. */
#define KOS_CERT_MAGIC0 0x43534f4bu  /* "KOSC" */
#define KOS_CERT_MAGIC1 0x31444552u  /* "RED1" */
typedef struct kos_cert_head {
    uint32_t magic[2];
    uint32_t version;     /* 1 */
    uint32_t cert_len;
    uint32_t key_len;
    uint32_t checksum;    /* kos_cert_checksum over the lengths and the payload */
    uint32_t imported_lo, imported_hi;  /* UTC seconds of the import, 0 if the clock was not trusted */
} kos_cert_head_t;

#define KOS_CERT_RECORD_MAX ((uint32_t)sizeof(kos_cert_head_t) + KOS_CERT_CHAIN_MAX + KOS_CERT_KEY_MAX)

/* FNV-1a: it finds a torn or damaged record, it is not a signature (the
 * folder's protection is the kernel's). */
static inline uint32_t kos_cert_checksum(const kos_cert_head_t* h, const uint8_t* payload) {
    uint32_t x = 2166136261u;
    const uint32_t lens[2] = {h->cert_len, h->key_len};
    const uint8_t* p = (const uint8_t*)lens;
    for (uint32_t i = 0; i < sizeof lens; ++i) x = (x ^ p[i]) * 16777619u;
    const uint32_t n = h->cert_len + h->key_len;
    for (uint32_t i = 0; i < n; ++i) x = (x ^ payload[i]) * 16777619u;
    return x;
}

static inline int kos_cert_name_ok(const char* name) {
    uint32_t n = 0;
    for (; name[n]; ++n) {
        const char c = name[n];
        if (n >= KOS_CERT_NAME_MAX ||
            !((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_'))
            return 0;
    }
    return n > 0;
}

#endif
