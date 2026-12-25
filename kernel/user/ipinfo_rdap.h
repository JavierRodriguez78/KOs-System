#ifndef KOS_IPINFO_RDAP_H
#define KOS_IPINFO_RDAP_H
/* ipinfo's RDAP client (#444, kernel/docs/ipinfo-tls.md): one GET over
   TLS 1.3 to a server the launcher chose, verified against the bundled
   Mozilla roots. Never plaintext, never TLS 1.2. */
#include <kos/user_ipinfo.h>
#include "rdap_json.h"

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
#endif
