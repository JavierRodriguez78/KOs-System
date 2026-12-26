#ifndef KOS_BROWSER_NET_H
#define KOS_BROWSER_NET_H
/* KOs Browser's network (#171, phase 1): one document (or one of a page's
   own requests, #172) at a time, fetched
   over the TCP broker with the browser's own DNS. https:// runs TLS 1.3
   through web_tls.c in strict mode against Mozilla's root store (KCA2,
   pinned by web_roots.h); a failure never falls back to plain HTTP.
   http:// is fetched only when the caller asked for it (a typed address)
   and the page is marked not secure. The kernel lets this process reach
   ports 80 and 443 of public addresses only (BrowserEndpoint).

   Calls never wait for the network: step does a bounded amount of work
   and returns, so the window keeps answering. */
#include "web_url.h"
#include <stddef.h>

enum { BROWSER_NET_MORE = 1, BROWSER_NET_DONE = 0, BROWSER_NET_FAILED = -1 };

struct browser_net_page {
    unsigned status;                   /* HTTP status */
    char mime[96], charset[48];        /* lower case; empty when absent */
    char location[WEB_URL_INPUT_MAX + 1];
    const unsigned char *body;         /* valid until the next begin */
    size_t length;
    int secure;                        /* a verified TLS 1.3 session */
    int time_unverified;               /* certificates checked against the RTC, +-1 day */
    char tls[64];                      /* protocol and cipher suite */
    const char *phase;                 /* what the fetch is doing now */
    const char *error;                 /* set when step returns FAILED */
};

/* Serialize a parsed absolute http(s) URL: scheme://host[:port]path[?query]
   without the fragment. Zero when it does not fit. */
size_t browser_url_text(const struct web_url *url, char *out, size_t capacity);
/* Start fetching url (http or https; GET). FAILED with page()->error set
   when it cannot start. A fetch in progress is cancelled first. */
int browser_net_begin(const struct web_url *url);
/* Work for at most budget_ms. MORE while the fetch runs. */
int browser_net_step(unsigned budget_ms);
/* Abort the fetch in progress and release its connection. */
void browser_net_cancel(void);
/* Unix milliseconds for a page's Date: trusted UTC, else the RTC, else 0 */
uint64_t browser_utc_ms(void);
const struct browser_net_page *browser_net_page(void);
/* The address being fetched (after the redirects followed) */
const struct web_url *browser_net_url(void);
/* After DONE with a 3xx status: the redirect's target, checked by web_url's
   policy (never from https to http, at most WEB_URL_MAX_REDIRECTS). document
   is the navigation's first URL; hops counts redirects followed. Zero, or
   a web_http_result. */
int browser_net_redirect(const struct web_url *document, unsigned hops, struct web_url *out);
/* The same for a page's own request (#172): document is the page's
   address, and the target must keep its origin (WEB_URL_RESOURCE_REDIRECT) */
int browser_net_resource_redirect(const struct web_url *document, unsigned hops, struct web_url *out);

#endif
