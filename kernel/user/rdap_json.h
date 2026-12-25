#ifndef KOS_RDAP_JSON_H
#define KOS_RDAP_JSON_H
/* What ipinfo shows of an RDAP answer (RFC 9083, #444): a domain or an IP
   network, read from the JSON with fixed buffers and no allocation. Also the
   HTTP/1.1 response around it. No system calls: the host tests
   (kernel/tests/net/test_rdap.c) run it as it is. */
#include <stddef.h>
#include <stdint.h>

#define RDAP_FIELD 64
#define RDAP_LIST 160
#define RDAP_TOKENS 6144          /* tokens of one answer; past that the answer is refused */
#define RDAP_DEPTH 24             /* nesting */

typedef struct {
    int not_found;                /* errorCode 404, or HTTP 404 */
    char kind[16];                /* "domain", "ip network" */
    char handle[RDAP_FIELD];
    char name[RDAP_FIELD];        /* the domain (ldhName), or the network's name */
    char holder[RDAP_FIELD];      /* the registrant's fn or org */
    char registrar[RDAP_FIELD];
    char range[RDAP_FIELD];       /* start - end, or the CIDR */
    char country[8];
    char type[RDAP_FIELD];        /* the network's type: ALLOCATED PA... */
    char created[32];             /* events: registration */
    char updated[32];             /* last changed */
    char expires[32];             /* expiration */
    char status[RDAP_LIST];       /* comma-separated */
    char abuse[RDAP_FIELD];       /* the abuse contact's email (or fn) */
    char nameservers[RDAP_LIST];  /* comma-separated */
} rdap_result;

enum {
    RDAP_OK = 0,
    RDAP_E_SYNTAX = -1,           /* not JSON */
    RDAP_E_LIMIT = -2,            /* too many tokens or too deep */
    RDAP_E_SHAPE = -3,            /* JSON, but not an RDAP object */
};

/* Parses `json` (len bytes) into out. RDAP_OK, or a negative RDAP_E_*. */
int rdap_parse(const char *json, size_t len, rdap_result *out);

/* An HTTP/1.1 response read whole (the server closed): the status, and the
   body decoded in place (chunked or not) at *body. `location` gets the
   Location header of a redirect. 0, or -1 when the response is malformed. */
int rdap_http_response(char *bytes, size_t len, unsigned *status, char **body, size_t *body_len,
                       char *location, size_t location_size);

/* The bytes of a GET for `path` on `host` (RFC 9082: Accept application/rdap+json),
   or 0 when it does not fit. */
size_t rdap_http_request(char *out, size_t size, const char *host, const char *path);

/* Unix seconds of a civil UTC date, or 0 outside 1970..2099 */
uint64_t rdap_unix_seconds(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                           unsigned second);
#endif
