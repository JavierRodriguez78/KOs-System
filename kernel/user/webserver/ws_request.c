/* Normalized request (ws_request.h). Freestanding. */
#include "ws_request.h"

static void ws_r_copy(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    while (n--) *d++ = *s++;
}

static void ws_r_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

int32_t ws_request_init(ws_request* req, uint8_t method, uint8_t secure,
                        const char* path, size_t path_length,
                        const char* query, size_t query_length) {
    if (!req || !path) return WS_E_INVALID;
    if (method != WS_METHOD_GET && method != WS_METHOD_HEAD) return WS_E_METHOD;
    if (secure > 1) return WS_E_INVALID;
    if (path_length > WS_PATH_MAX || (query && query_length > WS_QUERY_MAX)) return WS_E_TOO_LONG;
    if (path_length == 0 || path[0] != '/') return WS_E_INVALID;
    for (size_t i = 0; i < path_length; ++i)
        if (path[i] == 0) return WS_E_INVALID;
    /* the raw query: printable ASCII only (the parser keeps it encoded) */
    for (size_t i = 0; query && i < query_length; ++i)
        if ((unsigned char)query[i] < 0x21 || (unsigned char)query[i] > 0x7E) return WS_E_INVALID;

    ws_param params[WS_PARAMS_MAX];
    uint8_t count = 0;
    size_t i = 0;
    while (query && i < query_length) {
        const size_t start = i;
        size_t eq = 0;
        int has_eq = 0;
        while (i < query_length && query[i] != '&') {
            if (query[i] == '=' && !has_eq) { has_eq = 1; eq = i; }
            ++i;
        }
        if (i > start) {    /* "a=1&&b": the empty piece is skipped */
            if (count == WS_PARAMS_MAX) return WS_E_TOO_LONG;
            ws_param* p = &params[count++];
            p->key_offset = (uint16_t)start;
            p->key_length = (uint16_t)((has_eq ? eq : i) - start);
            p->value_offset = (uint16_t)(has_eq ? eq + 1 : i);
            p->value_length = (uint16_t)(has_eq ? i - eq - 1 : 0);
        }
        ++i;    /* past '&' */
    }

    ws_r_zero(req, sizeof *req);
    req->method = method;
    req->secure = secure;
    req->path_length = (uint16_t)path_length;
    ws_r_copy(req->path, path, path_length);
    if (query) {
        req->has_query = 1;
        req->query_length = (uint16_t)query_length;
        ws_r_copy(req->query, query, query_length);
    }
    req->param_count = count;
    ws_r_copy(req->params, params, sizeof(ws_param) * count);
    return WS_OK;
}
