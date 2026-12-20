#ifndef KOS_WEB_URL_H
#define KOS_WEB_URL_H

#include <stddef.h>

#define WEB_URL_HOST_CAP 254
#define WEB_URL_PATH_CAP 512
#define WEB_URL_QUERY_CAP 256
#define WEB_URL_FRAGMENT_CAP 128
#define WEB_URL_INPUT_MAX 1200
#define WEB_URL_MAX_REDIRECTS 5u

enum web_url_scheme { WEB_URL_KOS = 1, WEB_URL_HTTP, WEB_URL_HTTPS };
enum web_url_result {
    WEB_URL_OK = 0, WEB_URL_INVALID, WEB_URL_UNSUPPORTED, WEB_URL_TOO_LONG,
    WEB_URL_BLOCKED, WEB_URL_REDIRECT_LIMIT
};
enum web_url_use {
    WEB_URL_USER_NAVIGATION, WEB_URL_LINK, WEB_URL_RESOURCE,
    WEB_URL_NAV_REDIRECT, WEB_URL_RESOURCE_REDIRECT
};

/* Produced by web_url_parse. Components are NUL-terminated. Query/fragment
 * exclude delimiters; the presence flags distinguish missing from empty. */
struct web_url {
    enum web_url_scheme scheme;
    unsigned short port;
    char host[WEB_URL_HOST_CAP];
    char path[WEB_URL_PATH_CAP];
    char query[WEB_URL_QUERY_CAP];
    char fragment[WEB_URL_FRAGMENT_CAP];
    unsigned char has_query;
    unsigned char has_fragment;
};

/* base may be NULL, otherwise it must be a successful parse. out may alias
 * base. On error out remains unchanged. Input is a counted byte span. */
enum web_url_result web_url_parse(const char *input, size_t length,
                                 const struct web_url *base, struct web_url *out);

/* Internal pages have no shared origin. */
int web_url_same_origin(const struct web_url *a, const struct web_url *b);

/* All non-NULL URLs must come from the parser. document is the initiating
 * document. previous is mandatory only for redirects and is the current URL;
 * redirects_followed counts completed hops, starting at zero. */
enum web_url_result web_url_check(enum web_url_use use,
                                  const struct web_url *document,
                                  const struct web_url *previous,
                                  const struct web_url *target,
                                  unsigned redirects_followed);

#endif
