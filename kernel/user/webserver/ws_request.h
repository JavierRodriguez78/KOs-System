/* Normalized request and route match: what the core hands to a handler
 * (#628, kernel/docs/webserver-engine.md).
 *
 * The HTTP parser (#616) fills a ws_request after it has checked framing,
 * headers and limits. A handler never sees raw header bytes. Everything is
 * bounded and fixed: lengths are 16-bit, parameters are offsets into the
 * query, never pointers, so the same record can later cross to a Ring 3
 * worker (#629) unchanged on i386 and x86-64. */
#ifndef KOS_WS_REQUEST_H
#define KOS_WS_REQUEST_H

#include "ws_config.h"

enum ws_method { WS_METHOD_GET = 1, WS_METHOD_HEAD = 2 };

enum {
    WS_PATH_MAX = 1024,     /* bytes of the decoded path */
    WS_QUERY_MAX = 1024,    /* bytes of the raw query (without '?') */
    WS_PARAMS_MAX = 16,     /* parameters split from the query */
    WS_INDEX_NAME_LEN = 10  /* strlen("index.html") */
};

/* One "key=value" (or "key") of the query, as offsets into ws_request.query.
 * Bytes are raw: a handler that wants them decodes them itself. */
typedef struct ws_param {
    uint16_t key_offset, key_length;
    uint16_t value_offset, value_length;   /* value_length 0 and no '=': flag */
} ws_param;

typedef struct ws_request {
    uint8_t method;                 /* enum ws_method */
    uint8_t secure;                 /* 1: arrived over TLS */
    uint8_t has_query;
    uint8_t param_count;
    uint16_t path_length;
    uint16_t query_length;
    char path[WS_PATH_MAX + 1];     /* decoded once, starts with '/', NUL-terminated */
    char query[WS_QUERY_MAX + 1];
    ws_param params[WS_PARAMS_MAX];
} ws_request;

/* Fills *req; method must be GET or HEAD (WS_E_METHOD otherwise). query may
 * be NULL (no '?'). WS_E_TOO_LONG past the limits or past WS_PARAMS_MAX
 * parameters; WS_E_INVALID for a path not starting with '/' or holding NUL.
 * On failure *req is left unchanged. */
int32_t ws_request_init(ws_request* req, uint8_t method, uint8_t secure,
                        const char* path, size_t path_length,
                        const char* query, size_t query_length);

/* What the router chose for a request. target is the logical path that is
 * served ("/" + "index.html" for a directory), rel the same without the
 * route prefix, both NUL-terminated. */
typedef struct ws_route_match {
    uint8_t route;                  /* index in ws_config.routes */
    uint8_t handler;                /* index in the engine's registry */
    uint16_t target_length;
    uint16_t rel_offset;            /* target + rel_offset = path below the prefix */
    char ext[WS_EXT_MAX + 1];       /* the target's extension, lowercase */
    char target[WS_PATH_MAX + WS_INDEX_NAME_LEN + 1];
} ws_route_match;

#endif
