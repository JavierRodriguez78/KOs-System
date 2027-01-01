/* Router (ws_router.h). Freestanding, no adapters: it only reads the
 * configuration and the route map the engine bound. */
#include "ws_router.h"

static char ws_lc(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

static void ws_rt_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

static size_t ws_rt_len(const char* s, size_t cap) {
    size_t n = 0;
    while (n < cap && s[n]) ++n;
    return n;
}

static int ws_rt_same(const char* a, const char* b, size_t cap) {
    for (size_t i = 0; i < cap; ++i) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

/* Bytes a decoded path may hold. Bytes >= 0x80 pass (UTF-8, checked by the
 * static module, #617); '%' would mean a second decoding. */
static int ws_path_byte_ok(unsigned char c) {
    if (c < 0x20 || c == 0x7F) return 0;
    switch (c) {
    case '\\': case '%': case ':': case '*': case '?': case '"': case '<': case '>': case '|':
        return 0;
    default:
        return 1;
    }
}

static int32_t ws_path_check(const char* p, size_t n) {
    if (n == 0 || p[0] != '/') return WS_E_FORBIDDEN;
    size_t i = 1;
    while (i < n) {
        const size_t start = i;
        while (i < n && p[i] != '/') {
            if (!ws_path_byte_ok((unsigned char)p[i])) return WS_E_FORBIDDEN;
            ++i;
        }
        const size_t len = i - start;
        if (len == 0) return WS_E_FORBIDDEN;                    /* "//" */
        if (p[start] == '.') return WS_E_FORBIDDEN;             /* ".", "..", hidden */
        if (p[i - 1] == '.' || p[i - 1] == ' ') return WS_E_FORBIDDEN;  /* FAT drops these */
        for (size_t k = start; k + 1 < i; ++k)                  /* 8.3 alias: "~" + digit */
            if (p[k] == '~' && p[k + 1] >= '0' && p[k + 1] <= '9') return WS_E_FORBIDDEN;
        if (i < n) ++i;     /* past '/'; a final '/' ends the loop */
    }
    return WS_OK;
}

/* prefix covers target at a segment boundary, case ignored (FAT32) */
static size_t ws_prefix_covers(const char* prefix, const char* target, size_t tlen) {
    const size_t plen = ws_rt_len(prefix, WS_ROUTE_PREFIX_MAX + 1);
    if (plen == 1) return 1;                /* "/" */
    if (plen > tlen) return 0;
    for (size_t i = 0; i < plen; ++i)
        if (ws_lc(prefix[i]) != ws_lc(target[i])) return 0;
    return (target[plen] == '/' || target[plen] == 0) ? plen : 0;
}

int32_t ws_route_request(const ws_engine* e, const ws_request* req, ws_route_match* m) {
    if (!e || !req || !m) return WS_E_INVALID;
    const size_t n = req->path_length;
    if (n > WS_PATH_MAX) return WS_E_TOO_LONG;
    int32_t r = ws_path_check(req->path, n);
    if (r) return r;

    ws_route_match out;
    ws_rt_zero(&out, sizeof out);
    for (size_t i = 0; i < n; ++i) out.target[i] = req->path[i];
    size_t tlen = n;
    if (req->path[n - 1] == '/') {
        static const char index[] = "index.html";
        for (size_t i = 0; i < WS_INDEX_NAME_LEN; ++i) out.target[tlen++] = index[i];
    }
    out.target_length = (uint16_t)tlen;

    /* extension of the last segment, lowercase */
    size_t seg = tlen;
    while (seg > 0 && out.target[seg - 1] != '/') --seg;
    size_t dot = tlen;
    for (size_t i = seg; i < tlen; ++i)
        if (out.target[i] == '.') dot = i;
    if (dot == tlen || tlen - dot > WS_EXT_MAX) return WS_E_FORBIDDEN;
    for (size_t i = dot; i < tlen; ++i) out.ext[i - dot] = ws_lc(out.target[i]);

    const ws_config* c = &e->config;
    int best = -1, covered = 0;
    size_t best_len = 0;
    for (uint8_t i = 0; i < c->route_count; ++i) {
        const size_t plen = ws_prefix_covers(c->routes[i].prefix, out.target, tlen);
        if (!plen) continue;
        covered = 1;
        for (uint8_t k = 0; k < c->routes[i].ext_count; ++k)
            if (ws_rt_same(c->routes[i].ext[k], out.ext, WS_EXT_MAX + 1) && (best < 0 || plen > best_len)) {
                best = i;
                best_len = plen;
            }
    }
    if (best < 0) return covered ? WS_E_FORBIDDEN : WS_E_NOT_FOUND;
    out.route = (uint8_t)best;
    out.handler = e->route_handler[best];
    out.rel_offset = (uint16_t)(best_len == 1 ? 1 : best_len + 1);
    *m = out;
    return WS_OK;
}
