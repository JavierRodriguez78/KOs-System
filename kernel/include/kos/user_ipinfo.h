#ifndef KOS_USER_IPINFO_H
#define KOS_USER_IPINFO_H

/* `ipinfo HOST|IP`: where an address or a name is hosted, and who holds it,
   from DNS and WHOIS (kernel/docs/networking.md#ipinfo).

   The trusted launcher validates the target, asks every question itself and
   keeps the answers in a report. The Ring 3 applet only reads the report of
   its own launch (IPINFO_REPORT: destination, sizeof(kos_ipinfo_t), 0) and
   prints it: it cannot choose a name to ask about. */

#include <kos/user_syscall.h>

#define KOS_SC_IPINFO_REPORT   49
#define KOS_IPINFO_NAME        96      /* a DNS name, NUL included (longer ones are cut, '+' at the end) */
#define KOS_IPINFO_ADDRESSES    8
#define KOS_IPINFO_SERVERS      6
#define KOS_IPINFO_MAIL         6
#define KOS_IPINFO_CAA          4
#define KOS_IPINFO_TEXT       480

/* kos_ipinfo_t.have: what was answered */
#define KOS_IPINFO_HAVE_ADDRESS   0x0001u   /* addresses[] */
#define KOS_IPINFO_HAVE_PTR       0x0002u
#define KOS_IPINFO_HAVE_ORIGIN    0x0004u   /* asn, prefix, cc, registry, allocated */
#define KOS_IPINFO_HAVE_AS_NAME   0x0008u
#define KOS_IPINFO_HAVE_ZONE      0x0010u   /* zone and its SOA */
#define KOS_IPINFO_HAVE_NS        0x0020u
#define KOS_IPINFO_HAVE_MX        0x0040u
#define KOS_IPINFO_HAVE_TXT       0x0080u
#define KOS_IPINFO_HAVE_CAA       0x0100u
#define KOS_IPINFO_HAVE_CNAME     0x0200u
#define KOS_IPINFO_MX_OF_ZONE     0x0400u   /* the name has no MX: these are the zone's */
#define KOS_IPINFO_TXT_OF_ZONE    0x0800u   /* the same for TXT */
#define KOS_IPINFO_NXDOMAIN       0x1000u   /* the name does not exist */
#define KOS_IPINFO_NO_NETWORK     0x2000u   /* no configured interface or DNS server */
#define KOS_IPINFO_PRIVATE        0x4000u   /* a private, loopback or reserved address: not on the Internet */
#define KOS_IPINFO_TRUNCATED      0x8000u   /* an answer did not fit in 512 bytes: what came is shown */
#define KOS_IPINFO_HAVE_WHOIS_DOMAIN  0x10000u  /* whois_domain */
#define KOS_IPINFO_HAVE_WHOIS_NETWORK 0x20000u  /* whois_network */
#define KOS_IPINFO_WHOIS_OFF          0x40000u  /* this kernel has no WHOIS transport */
#define KOS_IPINFO_WHOIS_NO_ENTROPY   0x80000u  /* no trusted entropy source: TCP cannot start */

#define KOS_IPINFO_FIELD       64      /* a WHOIS value, NUL included (longer ones are cut) */

/* What a WHOIS server (RFC 3912, port 43) says about the name's domain or
   about addresses[0]'s network. Empty fields were not in the answer. */
typedef struct kos_ipinfo_whois {
    int32_t error;                 /* 0, or the KOS_SC_E_* of the last exchange that failed */
    uint8_t hops;                  /* servers asked (IANA, registry, registrar...) */
    uint8_t not_found;             /* the server answered that it has no such record */
    uint8_t pad[2];
    char server[KOS_IPINFO_NAME];  /* the server whose answer is shown */
    char holder[KOS_IPINFO_FIELD]; /* registrant, or the network's organisation */
    char registrar[KOS_IPINFO_FIELD];
    char name[KOS_IPINFO_FIELD];   /* the network's name */
    char range[KOS_IPINFO_FIELD];  /* NetRange, inetnum or CIDR */
    char country[KOS_IPINFO_FIELD];
    char created[KOS_IPINFO_FIELD];
    char updated[KOS_IPINFO_FIELD];
    char expires[KOS_IPINFO_FIELD];
    char status[KOS_IPINFO_FIELD];
    char abuse[KOS_IPINFO_FIELD];  /* where to report abuse */
} kos_ipinfo_whois_t;

typedef struct kos_ipinfo_caa {
    uint8_t flags;
    char tag[15];                  /* issue, issuewild, iodef... */
    char value[KOS_IPINFO_NAME];
} kos_ipinfo_caa_t;

typedef struct kos_ipinfo {
    uint32_t size;                 /* sizeof(kos_ipinfo_t) */
    uint32_t have;                 /* KOS_IPINFO_* */
    uint32_t elapsed_ms;           /* the launcher's questions, in all */
    uint32_t queries;              /* questions asked */
    char target[KOS_IPINFO_NAME];  /* as typed */
    uint8_t is_address;            /* the target was a dotted quad */
    uint8_t address_count;
    uint8_t server_count;
    uint8_t mail_count;
    uint8_t caa_count;
    uint8_t pad[3];
    uint32_t addresses[KOS_IPINFO_ADDRESSES];   /* A records, or the address typed */
    char cname[KOS_IPINFO_NAME];   /* the last name of the CNAME chain */
    char ptr[KOS_IPINFO_NAME];     /* reverse name of addresses[0] */

    /* addresses[0]'s network (Team Cymru, <d.c.b.a>.origin.asn.cymru.com) */
    uint32_t asn;
    char prefix[20];               /* 80.58.0.0/16 */
    char cc[3];                    /* country of the registration, ISO 3166 */
    char registry[11];             /* ripencc, arin, lacnic, apnic, afrinic */
    char allocated[12];            /* 1998-11-03 */
    char country[32];              /* the country's name, when known */
    char as_name[KOS_IPINFO_NAME]; /* the organisation holding the AS */

    /* The zone that holds the name: its start of authority */
    char zone[KOS_IPINFO_NAME];
    char soa_primary[KOS_IPINFO_NAME];  /* primary name server */
    char soa_contact[KOS_IPINFO_NAME];  /* the zone's contact, as an email address */
    uint32_t soa_serial, soa_refresh, soa_retry, soa_expire, soa_minimum;
    char servers[KOS_IPINFO_SERVERS][KOS_IPINFO_NAME];      /* the zone's NS */
    uint16_t mail_preference[KOS_IPINFO_MAIL];
    char mail[KOS_IPINFO_MAIL][KOS_IPINFO_NAME];            /* the name's MX, or the zone's */
    kos_ipinfo_caa_t caa[KOS_IPINFO_CAA];                   /* CAs allowed to issue certificates */
    char txt[KOS_IPINFO_TEXT];     /* the name's TXT records, one per line */

    /* WHOIS: who registered the zone's domain, and addresses[0]'s network */
    uint32_t whois_ms;             /* the WHOIS exchanges, in all */
    kos_ipinfo_whois_t whois_domain;
    kos_ipinfo_whois_t whois_network;
} kos_ipinfo_t;

#if defined(__i386__)
static inline int32_t kos_user_ipinfo(kos_ipinfo_t* out) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_IPINFO_REPORT),
                             (uint32_t)(uintptr_t)out, sizeof(*out), 0);
}
#endif

#endif
