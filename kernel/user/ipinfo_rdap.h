#ifndef KOS_IPINFO_RDAP_H
#define KOS_IPINFO_RDAP_H
/* ipinfo's RDAP client (#444, kernel/docs/ipinfo-tls.md): one GET over
   TLS 1.3 to a server the launcher chose, verified against the bundled
   Mozilla roots. Never plaintext, never TLS 1.2. */
#include <kos/user_ipinfo.h>
#include "rdap_json.h"
#include "cert_report.h"

typedef struct {
    int ok;                       /* result holds the answer */
    int unverified_time;          /* the certificates' dates were checked against the RTC */
    const char *error;            /* why not, when !ok */
    rdap_result result;
} ipinfo_rdap_answer;

/* Sets up TLS once (the entropy, the roots): 0, or a message for why not */
const char *ipinfo_rdap_start(void);
void ipinfo_rdap_ask(const kos_ipinfo_rdap_t *query, ipinfo_rdap_answer *out);
void ipinfo_rdap_stop(void);

/* The certificate port 443 of `address` presents for `identity` (a name: SNI
   and the name check; an IPv4 literal: no SNI, its IP SAN is checked). A
   handshake only, even with a certificate that does not verify (#445). */
typedef struct {
    int ok;                       /* the handshake completed: report, flags, version, suite */
    const char *error;            /* why not */
    uint32_t flags;               /* MBEDTLS_X509_BADCERT_* of the chain; 0: valid */
    int no_time;                  /* no usable clock: the dates were not checked */
    int unverified_time;          /* the dates were checked against the RTC */
    uint64_t now;                 /* Unix seconds used, 0 when none */
    char version[16];
    char suite[64];
    char failure[40];             /* error's text when it carries a code */
    char distrust_after[24];      /* the root's Mozilla distrust date, when it has one */
    cert_report report;
} ipinfo_cert_answer;
void ipinfo_cert_inspect(uint32_t address, const char *identity, ipinfo_cert_answer *out);
#endif
