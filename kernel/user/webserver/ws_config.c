/* Web server configuration model: defaults, validation, text and IPC record.
 * See ws_config.h and kernel/docs/webserver-engine.md. Freestanding: no libc,
 * no system calls, no allocation. */
#include "ws_config.h"
#include "ws_handler.h"

/* ---- small byte helpers (no libc in Ring 3 builds of this file) ---- */

static size_t ws_strnlen(const char* s, size_t cap) {
    size_t n = 0;
    while (n < cap && s[n]) ++n;
    return n;
}

static char ws_lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

/* a[0..n) equals the NUL-terminated b exactly */
static int ws_span_is(const char* a, size_t n, const char* b) {
    size_t i = 0;
    for (; i < n; ++i)
        if (!b[i] || a[i] != b[i]) return 0;
    return b[i] == 0;
}

/* same, ASCII case ignored (FAT32 names are case-insensitive) */
static int ws_span_is_nocase(const char* a, size_t n, const char* b) {
    size_t i = 0;
    for (; i < n; ++i)
        if (!b[i] || ws_lower(a[i]) != b[i]) return 0;
    return b[i] == 0;
}

static void ws_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

static void ws_copy(void* dst, const void* src, size_t n) {
    uint8_t* d = (uint8_t*)dst;
    const uint8_t* s = (const uint8_t*)src;
    while (n--) *d++ = *s++;
}

static int ws_diag_set(ws_diag* d, int32_t code, uint8_t field, uint16_t line) {
    if (d) { d->code = code; d->field = field; d->line = line; }
    return code;
}

/* ---- defaults ---- */

void ws_config_defaults(ws_config* c) {
    ws_zero(c, sizeof *c);
    c->version = WS_CONFIG_VERSION;
    c->listen_addr = WS_LOOPBACK_ADDR;
    c->expose = WS_EXPOSE_LOOPBACK;
    c->http_port = WS_HTTP_PORT_DEF;
    c->https_port = WS_HTTPS_PORT_DEF;
    c->tls_min = WS_TLS_13;
    c->max_connections = WS_MAX_CONNECTIONS_DEF;
    c->buffer_bytes = WS_BUFFER_DEF;
    c->request_line_max = WS_REQUEST_LINE_DEF;
    c->header_bytes_max = WS_HEADER_BYTES_DEF;
    c->header_count_max = WS_HEADER_COUNT_DEF;
    c->header_timeout_ms = WS_HEADER_TIMEOUT_DEF;
    c->send_timeout_ms = WS_SEND_TIMEOUT_DEF;
    c->file_bytes_max = WS_FILE_BYTES_DEF;
    c->handler_count = 1;
    ws_copy(c->handlers[0], "static", 7);
    c->route_count = 1;
    ws_copy(c->routes[0].prefix, "/", 2);
    ws_copy(c->routes[0].handler, "static", 7);
    c->routes[0].ext_count = 3;
    ws_copy(c->routes[0].ext[0], ".html", 6);
    ws_copy(c->routes[0].ext[1], ".htm", 5);
    ws_copy(c->routes[0].ext[2], ".css", 5);
}

/* ---- rules ---- */

static int ws_component_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_' || c == '.';
}

/* The content root: absolute, canonical, plain characters, no hidden or
 * dot components, and inside a place meant for publishing:
 *   /home/users/<uid>/<dir>[/...]   a folder inside one user's home
 *   /srv/<dir>[/...]                a site folder
 * The string check is the first line only: #617 resolves every request
 * through a read-only handle of this root, never by prefix alone. */
static int32_t ws_root_check(const char* root) {
    const size_t n = ws_strnlen(root, WS_ROOT_MAX + 1);
    if (n > WS_ROOT_MAX) return WS_E_TOO_LONG;
    if (n < 2 || root[0] != '/' || root[n - 1] == '/') return WS_E_ROOT;
    const char* comp[WS_ROOT_MAX / 2 + 1];
    size_t len[WS_ROOT_MAX / 2 + 1];
    size_t count = 0, i = 1;
    while (i <= n) {
        size_t start = i;
        while (i < n && root[i] != '/') {
            if (!ws_component_char(root[i])) return WS_E_ROOT;
            ++i;
        }
        const size_t l = i - start;
        if (l == 0 || l > WS_COMPONENT_MAX) return WS_E_ROOT; /* "//" or too long */
        if (root[start] == '.') return WS_E_ROOT;             /* ".", "..", hidden */
        comp[count] = root + start;
        len[count] = l;
        ++count;
        ++i;
    }
    if (count >= 4 && ws_span_is_nocase(comp[0], len[0], "home") &&
        ws_span_is_nocase(comp[1], len[1], "users")) {
        if (len[2] > 10) return WS_E_ROOT;
        for (size_t k = 0; k < len[2]; ++k)
            if (comp[2][k] < '0' || comp[2][k] > '9') return WS_E_ROOT;
        return WS_OK;
    }
    if (count >= 2 && ws_span_is_nocase(comp[0], len[0], "srv")) return WS_OK;
    return WS_E_ROOT;
}

static int ws_name_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '_';
}

static int ws_handler_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
}

/* ".ext": a dot and 1 to 8 of a-z 0-9. Lowercase only, so ".PHP" and ".php"
 * can never be two different things in a configuration. */
static int ws_ext_ok(const char* e, size_t cap) {
    const size_t n = ws_strnlen(e, cap);
    if (n < 2 || n > WS_EXT_MAX || e[0] != '.') return 0;
    for (size_t i = 1; i < n; ++i)
        if (!((e[i] >= 'a' && e[i] <= 'z') || (e[i] >= '0' && e[i] <= '9'))) return 0;
    return 1;
}

int ws_extension_valid(const char* ext) { return ext && ws_ext_ok(ext, WS_EXT_MAX + 1); }

int ws_is_code_extension(const char* ext) {
    static const char* const code[] = {
        ".php", ".php3", ".php4", ".php5", ".php7", ".php8", ".phtml", ".pht", ".phps", ".phar",
        ".inc", ".cgi", ".fcgi", ".pl", ".pm", ".py", ".pyc", ".rb", ".sh", ".bash", ".lua",
        ".asp", ".aspx", ".ashx", ".jsp", ".jspx", ".cfm", ".shtml", ".shtm", ".ssi",
        ".elf", ".uelf", ".exe", ".dll", ".so", ".bat", ".cmd",
    };
    if (!ext) return 0;
    const size_t n = ws_strnlen(ext, WS_EXT_MAX + 1);
    for (size_t i = 0; i < sizeof code / sizeof code[0]; ++i) {
        size_t k = 0;
        while (k < n && code[i][k] && ws_lower(ext[k]) == code[i][k]) ++k;
        if (k == n && code[i][k] == 0) return 1;
    }
    return 0;
}

/* "/" or "/a/b": components of 1-63 plain characters, none starting with a
 * dot, no trailing slash. Compared without case (FAT32 names). */
static int ws_prefix_ok(const char* p, size_t cap) {
    const size_t n = ws_strnlen(p, cap);
    if (n == 0 || n > WS_ROUTE_PREFIX_MAX || p[0] != '/') return 0;
    if (n == 1) return 1;
    if (p[n - 1] == '/') return 0;
    size_t i = 1;
    while (i < n) {
        const size_t start = i;
        while (i < n && p[i] != '/') {
            if (!ws_component_char(p[i])) return 0;
            ++i;
        }
        if (i == start || i - start > WS_COMPONENT_MAX || p[start] == '.') return 0;
        ++i;
    }
    return 1;
}

static int ws_same_nocase(const char* a, const char* b, size_t cap) {
    for (size_t i = 0; i < cap; ++i) {
        if (ws_lower(a[i]) != ws_lower(b[i])) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

static int32_t ws_routes_check(const ws_config* c) {
    if (c->route_count == 0 || c->route_count > WS_ROUTES_MAX) return WS_E_HANDLER;
    for (size_t i = 0; i < c->route_count; ++i) {
        const ws_route* r = &c->routes[i];
        if (!ws_prefix_ok(r->prefix, sizeof r->prefix)) return WS_E_INVALID;
        const size_t hn = ws_strnlen(r->handler, sizeof r->handler);
        if (hn == 0 || hn == sizeof r->handler) return WS_E_HANDLER;
        int enabled = 0;
        for (size_t h = 0; h < c->handler_count; ++h)
            if (ws_span_is(r->handler, hn, c->handlers[h])) enabled = 1;
        if (!enabled) return WS_E_HANDLER;      /* a route to a handler that is not enabled */
        if (r->ext_count == 0 || r->ext_count > WS_ROUTE_EXTS) return WS_E_INVALID;
        for (size_t k = 0; k < r->ext_count; ++k) {
            if (!ws_ext_ok(r->ext[k], sizeof r->ext[k])) return WS_E_INVALID;
            for (size_t j = 0; j < k; ++j)
                if (ws_same_nocase(r->ext[j], r->ext[k], sizeof r->ext[k])) return WS_E_DUPLICATE;
        }
        /* same prefix and a shared extension: two answers for one request */
        for (size_t j = 0; j < i; ++j) {
            const ws_route* o = &c->routes[j];
            if (!ws_same_nocase(o->prefix, r->prefix, sizeof r->prefix)) continue;
            for (size_t k = 0; k < r->ext_count; ++k)
                for (size_t m = 0; m < o->ext_count; ++m)
                    if (ws_same_nocase(o->ext[m], r->ext[k], sizeof r->ext[k])) return WS_E_DUPLICATE;
        }
    }
    return WS_OK;
}

static int32_t ws_address_check(uint32_t a, uint8_t expose) {
    const uint32_t top = a >> 24;
    if (expose > WS_EXPOSE_ALL) return WS_E_INVALID;
    if (a == 0) return expose == WS_EXPOSE_ALL ? WS_OK : WS_E_EXPOSE;   /* every interface */
    if (top == 0 || top >= 224) return WS_E_ADDRESS;  /* 0/8, multicast, reserved, broadcast */
    if (top == 127) return expose == WS_EXPOSE_LOOPBACK ? WS_OK : WS_E_EXPOSE;
    /* one LAN address: must be said, and "all" would be the wrong word */
    return expose == WS_EXPOSE_LAN ? WS_OK : WS_E_EXPOSE;
}

static int32_t ws_range(uint32_t v, uint32_t lo, uint32_t hi) {
    return (v < lo || v > hi) ? WS_E_RANGE : WS_OK;
}

uint32_t ws_config_memory(const ws_config* c) {
    /* validated ranges keep this far below 2^32 */
    return c->max_connections * (c->buffer_bytes + c->header_bytes_max);
}

int32_t ws_config_validate(const ws_config* c, ws_diag* d) {
    if (!c) return ws_diag_set(d, WS_E_INVALID, WS_F_NONE, 0);
    if (c->version != WS_CONFIG_VERSION) return ws_diag_set(d, WS_E_VERSION, WS_F_FORMAT, 0);

    const size_t rn = ws_strnlen(c->root, sizeof c->root);
    if (rn == sizeof c->root) return ws_diag_set(d, WS_E_TOO_LONG, WS_F_ROOT, 0);
    if (rn) {
        int32_t r = ws_root_check(c->root);
        if (r) return ws_diag_set(d, r, WS_F_ROOT, 0);
    }

    int32_t r = ws_address_check(c->listen_addr, c->expose);
    if (r) return ws_diag_set(d, r, r == WS_E_ADDRESS ? WS_F_LISTEN : WS_F_EXPOSE, 0);

    if (c->http_enabled > 1) return ws_diag_set(d, WS_E_INVALID, WS_F_HTTP, 0);
    if (c->https_enabled > 1) return ws_diag_set(d, WS_E_INVALID, WS_F_HTTPS, 0);
    if (c->privileged_ports > 1) return ws_diag_set(d, WS_E_INVALID, WS_F_PRIVILEGED, 0);
    if ((c->http_enabled || c->https_enabled) && !rn)
        return ws_diag_set(d, WS_E_NO_ROOT, WS_F_ROOT, 0);

    /* Both ports are checked even when one side is off: enabling it later
     * must not create a clash. */
    if (c->http_port == 0) return ws_diag_set(d, WS_E_PORT, WS_F_HTTP_PORT, 0);
    if (c->https_port == 0) return ws_diag_set(d, WS_E_PORT, WS_F_HTTPS_PORT, 0);
    if (c->http_port == c->https_port) return ws_diag_set(d, WS_E_DUPLICATE, WS_F_HTTPS_PORT, 0);
    if (!c->privileged_ports) {
        if (c->http_port < 1024) return ws_diag_set(d, WS_E_PORT, WS_F_HTTP_PORT, 0);
        if (c->https_port < 1024) return ws_diag_set(d, WS_E_PORT, WS_F_HTTPS_PORT, 0);
    }

    if (c->tls_min != WS_TLS_13) return ws_diag_set(d, WS_E_TLS, WS_F_TLS_MIN, 0);
    const size_t cn = ws_strnlen(c->certificate, sizeof c->certificate);
    if (cn == sizeof c->certificate) return ws_diag_set(d, WS_E_TOO_LONG, WS_F_CERTIFICATE, 0);
    for (size_t i = 0; i < cn; ++i)
        if (!ws_name_char(c->certificate[i])) return ws_diag_set(d, WS_E_INVALID, WS_F_CERTIFICATE, 0);
    if (c->https_enabled && !cn) return ws_diag_set(d, WS_E_TLS, WS_F_CERTIFICATE, 0);

    static const struct { uint8_t field; uint32_t lo, hi; } lim[] = {
        { WS_F_MAX_CONNECTIONS, WS_MAX_CONNECTIONS_MIN, WS_MAX_CONNECTIONS_MAX },
        { WS_F_BUFFER, WS_BUFFER_MIN, WS_BUFFER_MAX },
        { WS_F_REQUEST_LINE, WS_REQUEST_LINE_MIN, WS_REQUEST_LINE_MAX },
        { WS_F_HEADER_BYTES, WS_HEADER_BYTES_MIN, WS_HEADER_BYTES_MAX },
        { WS_F_HEADER_COUNT, WS_HEADER_COUNT_MIN, WS_HEADER_COUNT_MAX },
        { WS_F_HEADER_TIMEOUT, WS_HEADER_TIMEOUT_MIN, WS_HEADER_TIMEOUT_MAX },
        { WS_F_SEND_TIMEOUT, WS_SEND_TIMEOUT_MIN, WS_SEND_TIMEOUT_MAX },
        { WS_F_FILE_BYTES, WS_FILE_BYTES_MIN, WS_FILE_BYTES_MAX },
    };
    const uint32_t val[] = {
        c->max_connections, c->buffer_bytes, c->request_line_max, c->header_bytes_max,
        c->header_count_max, c->header_timeout_ms, c->send_timeout_ms, c->file_bytes_max,
    };
    for (size_t i = 0; i < sizeof lim / sizeof lim[0]; ++i)
        if (ws_range(val[i], lim[i].lo, lim[i].hi)) return ws_diag_set(d, WS_E_RANGE, lim[i].field, 0);
    /* the request line is part of the header block */
    if (c->request_line_max > c->header_bytes_max)
        return ws_diag_set(d, WS_E_LIMIT, WS_F_REQUEST_LINE, 0);
    if (ws_config_memory(c) > WS_MEMORY_BUDGET)
        return ws_diag_set(d, WS_E_LIMIT, WS_F_MAX_CONNECTIONS, 0);

    if (c->handler_count == 0 || c->handler_count > WS_CONFIG_HANDLERS)
        return ws_diag_set(d, WS_E_HANDLER, WS_F_HANDLERS, 0);
    for (size_t i = 0; i < c->handler_count; ++i) {
        const size_t hn = ws_strnlen(c->handlers[i], WS_HANDLER_ID_MAX + 1);
        if (hn == 0 || hn > WS_HANDLER_ID_MAX) return ws_diag_set(d, WS_E_HANDLER, WS_F_HANDLERS, 0);
        for (size_t k = 0; k < hn; ++k)
            if (!ws_handler_char(c->handlers[i][k])) return ws_diag_set(d, WS_E_HANDLER, WS_F_HANDLERS, 0);
        for (size_t j = 0; j < i; ++j)
            if (ws_span_is(c->handlers[i], hn, c->handlers[j]))
                return ws_diag_set(d, WS_E_DUPLICATE, WS_F_HANDLERS, 0);
    }
    r = ws_routes_check(c);
    if (r) return ws_diag_set(d, r, WS_F_ROUTE, 0);
    return ws_diag_set(d, WS_OK, WS_F_NONE, 0);
}

/* ---- text ---- */

static const char* const ws_keys[WS_F_COUNT] = {
    [WS_F_FORMAT] = "format", [WS_F_ROOT] = "root", [WS_F_LISTEN] = "listen",
    [WS_F_EXPOSE] = "expose", [WS_F_HTTP] = "http", [WS_F_HTTP_PORT] = "http_port",
    [WS_F_HTTPS] = "https", [WS_F_HTTPS_PORT] = "https_port", [WS_F_TLS_MIN] = "tls_min",
    [WS_F_CERTIFICATE] = "certificate", [WS_F_PRIVILEGED] = "privileged_ports",
    [WS_F_MAX_CONNECTIONS] = "max_connections", [WS_F_BUFFER] = "buffer_bytes",
    [WS_F_REQUEST_LINE] = "request_line_max", [WS_F_HEADER_BYTES] = "header_bytes_max",
    [WS_F_HEADER_COUNT] = "header_count_max", [WS_F_HEADER_TIMEOUT] = "header_timeout_ms",
    [WS_F_SEND_TIMEOUT] = "send_timeout_ms", [WS_F_FILE_BYTES] = "file_bytes_max",
    [WS_F_HANDLERS] = "handlers", [WS_F_ROUTE] = "route",
};

const char* ws_field_name(uint8_t field) {
    return (field > WS_F_NONE && field < WS_F_COUNT) ? ws_keys[field] : "-";
}

const char* ws_result_name(int32_t code) {
    static const char* const names[] = {
        "ok", "invalid", "format", "unknown key", "duplicate", "out of range",
        "root not allowed", "address not usable", "exposure mismatch", "port",
        "tls", "limit", "handler", "too long", "state", "adapter", "memory",
        "version", "nothing enabled", "no root", "table full", "again",
        "not found", "forbidden", "method not allowed", "cancelled", "timeout",
        "in use", "denied", "i/o", "headers too large",
    };
    const int32_t i = -code;
    return (i >= 0 && i < (int32_t)(sizeof names / sizeof names[0])) ? names[i] : "unknown";
}

static int32_t ws_parse_u32(const char* v, size_t n, uint32_t* out) {
    if (n == 0 || n > 10) return n ? WS_E_RANGE : WS_E_INVALID;
    uint64_t x = 0;
    for (size_t i = 0; i < n; ++i) {
        if (v[i] < '0' || v[i] > '9') return WS_E_INVALID;
        x = x * 10u + (uint64_t)(v[i] - '0');
    }
    if (x > 0xFFFFFFFFu) return WS_E_RANGE;
    *out = (uint32_t)x;
    return WS_OK;
}

static int32_t ws_parse_port(const char* v, size_t n, uint16_t* out) {
    uint32_t x;
    int32_t r = ws_parse_u32(v, n, &x);
    if (r) return r;
    if (x > 65535u) return WS_E_RANGE;
    *out = (uint16_t)x;
    return WS_OK;
}

static int32_t ws_parse_switch(const char* v, size_t n, const char* off, const char* on, uint8_t* out) {
    if (ws_span_is(v, n, off)) { *out = 0; return WS_OK; }
    if (ws_span_is(v, n, on)) { *out = 1; return WS_OK; }
    return WS_E_INVALID;
}

/* strict dotted quad: four decimal parts 0..255, no leading zeros, no spaces */
static int32_t ws_parse_ipv4(const char* v, size_t n, uint32_t* out) {
    uint32_t addr = 0;
    size_t i = 0;
    for (int part = 0; part < 4; ++part) {
        if (part) {
            if (i >= n || v[i] != '.') return WS_E_ADDRESS;
            ++i;
        }
        size_t start = i;
        uint32_t x = 0;
        while (i < n && v[i] >= '0' && v[i] <= '9' && i - start < 3) x = x * 10u + (uint32_t)(v[i++] - '0');
        const size_t len = i - start;
        if (len == 0 || x > 255u || (len > 1 && v[start] == '0')) return WS_E_ADDRESS;
        addr = (addr << 8) | x;
    }
    if (i != n) return WS_E_ADDRESS;
    *out = addr;
    return WS_OK;
}

static int32_t ws_parse_handlers(const char* v, size_t n, ws_config* c) {
    uint8_t count = 0;
    char ids[WS_CONFIG_HANDLERS][WS_HANDLER_ID_MAX + 1];
    ws_zero(ids, sizeof ids);
    size_t i = 0;
    for (;;) {
        while (i < n && v[i] == ' ') ++i;
        size_t start = i;
        while (i < n && v[i] != ',' && v[i] != ' ') ++i;
        const size_t len = i - start;
        while (i < n && v[i] == ' ') ++i;
        if (len == 0 || len > WS_HANDLER_ID_MAX) return WS_E_HANDLER;
        if (count == WS_CONFIG_HANDLERS) return WS_E_HANDLER;
        ws_copy(ids[count++], v + start, len);
        if (i == n) break;
        if (v[i] != ',') return WS_E_HANDLER;
        ++i;
    }
    ws_copy(c->handlers, ids, sizeof ids);
    c->handler_count = count;
    return WS_OK;   /* characters and duplicates: ws_config_validate */
}

/* "PREFIX HANDLER .ext[,.ext...]": fields separated by spaces; rules in
 * ws_routes_check */
static int32_t ws_parse_route(const char* v, size_t n, ws_config* c) {
    if (c->route_count == WS_ROUTES_MAX) return WS_E_FULL;
    ws_route r;
    ws_zero(&r, sizeof r);
    size_t i = 0, start = 0;
    while (i < n && v[i] != ' ') ++i;
    if (i == start) return WS_E_INVALID;
    if (i - start > WS_ROUTE_PREFIX_MAX) return WS_E_TOO_LONG;
    ws_copy(r.prefix, v + start, i - start);
    while (i < n && v[i] == ' ') ++i;
    start = i;
    while (i < n && v[i] != ' ') ++i;
    if (i == start || i - start > WS_HANDLER_ID_MAX) return WS_E_HANDLER;
    ws_copy(r.handler, v + start, i - start);
    while (i < n && v[i] == ' ') ++i;
    if (i == n) return WS_E_INVALID;
    for (;;) {
        start = i;
        while (i < n && v[i] != ',' && v[i] != ' ') ++i;
        if (i == start || i - start > WS_EXT_MAX) return WS_E_INVALID;
        if (r.ext_count == WS_ROUTE_EXTS) return WS_E_INVALID;
        ws_copy(r.ext[r.ext_count++], v + start, i - start);
        if (i == n) break;
        if (v[i] != ',') return WS_E_INVALID;
        ++i;
    }
    ws_copy(&c->routes[c->route_count++], &r, sizeof r);
    return WS_OK;
}

static int32_t ws_parse_value(ws_config* c, uint8_t field, const char* v, size_t n) {
    switch (field) {
    case WS_F_ROOT:
        if (n > WS_ROOT_MAX) return WS_E_TOO_LONG;
        ws_zero(c->root, sizeof c->root);
        ws_copy(c->root, v, n);
        return WS_OK;
    case WS_F_LISTEN: return ws_parse_ipv4(v, n, &c->listen_addr);
    case WS_F_EXPOSE:
        if (ws_span_is(v, n, "loopback")) c->expose = WS_EXPOSE_LOOPBACK;
        else if (ws_span_is(v, n, "lan")) c->expose = WS_EXPOSE_LAN;
        else if (ws_span_is(v, n, "all")) c->expose = WS_EXPOSE_ALL;
        else return WS_E_INVALID;
        return WS_OK;
    case WS_F_HTTP: return ws_parse_switch(v, n, "off", "on", &c->http_enabled);
    case WS_F_HTTPS: return ws_parse_switch(v, n, "off", "on", &c->https_enabled);
    case WS_F_PRIVILEGED: return ws_parse_switch(v, n, "deny", "allow", &c->privileged_ports);
    case WS_F_HTTP_PORT: return ws_parse_port(v, n, &c->http_port);
    case WS_F_HTTPS_PORT: return ws_parse_port(v, n, &c->https_port);
    case WS_F_TLS_MIN:
        if (!ws_span_is(v, n, "1.3")) return WS_E_TLS;
        c->tls_min = WS_TLS_13;
        return WS_OK;
    case WS_F_CERTIFICATE:
        if (n > WS_NAME_MAX) return WS_E_TOO_LONG;
        ws_zero(c->certificate, sizeof c->certificate);
        ws_copy(c->certificate, v, n);
        return WS_OK;
    case WS_F_MAX_CONNECTIONS: return ws_parse_u32(v, n, &c->max_connections);
    case WS_F_BUFFER: return ws_parse_u32(v, n, &c->buffer_bytes);
    case WS_F_REQUEST_LINE: return ws_parse_u32(v, n, &c->request_line_max);
    case WS_F_HEADER_BYTES: return ws_parse_u32(v, n, &c->header_bytes_max);
    case WS_F_HEADER_COUNT: return ws_parse_u32(v, n, &c->header_count_max);
    case WS_F_HEADER_TIMEOUT: return ws_parse_u32(v, n, &c->header_timeout_ms);
    case WS_F_SEND_TIMEOUT: return ws_parse_u32(v, n, &c->send_timeout_ms);
    case WS_F_FILE_BYTES: return ws_parse_u32(v, n, &c->file_bytes_max);
    case WS_F_HANDLERS: return ws_parse_handlers(v, n, c);
    case WS_F_ROUTE: return ws_parse_route(v, n, c);
    default: return WS_E_KEY;
    }
}

static int ws_blank(char ch) { return ch == ' ' || ch == '\t'; }

int32_t ws_config_parse(const char* text, size_t length, ws_config* out, ws_diag* d) {
    if (!text || !out) return ws_diag_set(d, WS_E_INVALID, WS_F_NONE, 0);
    if (length > WS_CONFIG_TEXT_MAX) return ws_diag_set(d, WS_E_TOO_LONG, WS_F_NONE, 0);
    ws_config c;
    ws_config_defaults(&c);
    uint32_t seen = 0;
    int have_format = 0;
    uint16_t line = 0;
    size_t pos = 0;
    while (pos < length) {
        ++line;
        size_t end = pos;
        while (end < length && text[end] != '\n') ++end;
        const size_t next = end < length ? end + 1 : end;
        if (end > pos && text[end - 1] == '\r') --end;
        if (end - pos > WS_CONFIG_LINE_MAX) return ws_diag_set(d, WS_E_TOO_LONG, WS_F_NONE, line);
        /* plain printable ASCII and tabs only: no NUL, no controls, no bytes >= 0x80 */
        size_t stop = end;
        for (size_t i = pos; i < end; ++i) {
            const unsigned char ch = (unsigned char)text[i];
            if (ch != '\t' && (ch < 0x20 || ch > 0x7E)) return ws_diag_set(d, WS_E_INVALID, WS_F_NONE, line);
            if (ch == '#' && stop == end) stop = i;
        }
        size_t a = pos, b = stop;
        while (a < b && ws_blank(text[a])) ++a;
        while (b > a && ws_blank(text[b - 1])) --b;
        pos = next;
        if (a == b) continue;

        size_t eq = a;
        while (eq < b && text[eq] != '=') ++eq;
        if (eq == b) return ws_diag_set(d, WS_E_INVALID, WS_F_NONE, line);
        size_t kb = eq;
        while (kb > a && ws_blank(text[kb - 1])) --kb;
        size_t va = eq + 1;
        while (va < b && ws_blank(text[va])) ++va;
        const char* key = text + a;
        const size_t klen = kb - a;
        const char* val = text + va;
        const size_t vlen = b - va;

        uint8_t field = WS_F_NONE;
        for (uint8_t f = WS_F_FORMAT; f < WS_F_COUNT; ++f)
            if (ws_span_is(key, klen, ws_keys[f])) { field = f; break; }

        if (!have_format) {
            /* the first setting must name the format and its version */
            if (field != WS_F_FORMAT) return ws_diag_set(d, WS_E_FORMAT, WS_F_FORMAT, line);
            const size_t nn = sizeof WS_CONFIG_FORMAT_NAME - 1;
            uint32_t version = 0;
            if (vlen <= nn + 1 || !ws_span_is(val, nn, WS_CONFIG_FORMAT_NAME) || val[nn] != ' ' ||
                ws_parse_u32(val + nn + 1, vlen - nn - 1, &version) || version != WS_CONFIG_VERSION)
                return ws_diag_set(d, WS_E_FORMAT, WS_F_FORMAT, line);
            have_format = 1;
            seen |= 1u << WS_F_FORMAT;
            continue;
        }
        if (field == WS_F_NONE) return ws_diag_set(d, WS_E_KEY, WS_F_NONE, line);
        if (field == WS_F_ROUTE) {
            if (!(seen & (1u << field))) c.route_count = 0;   /* routes given: no default route */
        } else if (seen & (1u << field)) {
            return ws_diag_set(d, WS_E_DUPLICATE, field, line);
        }
        seen |= 1u << field;
        int32_t r = ws_parse_value(&c, field, val, vlen);
        if (r) return ws_diag_set(d, r, field, line);
    }
    if (!have_format) return ws_diag_set(d, WS_E_FORMAT, WS_F_FORMAT, 0);
    int32_t r = ws_config_validate(&c, d);
    if (r) return r;
    ws_copy(out, &c, sizeof c);
    return WS_OK;
}

typedef struct ws_writer { char* p; size_t n, cap; int full; } ws_writer;

static void ws_put(ws_writer* w, const char* s, size_t n) {
    if (w->full || w->cap - w->n <= n) { w->full = 1; return; }   /* keep room for NUL */
    ws_copy(w->p + w->n, s, n);
    w->n += n;
}

static void ws_puts(ws_writer* w, const char* s) { ws_put(w, s, ws_strnlen(s, 4096)); }

static void ws_putu(ws_writer* w, uint32_t v) {
    char tmp[10];
    size_t n = 0;
    do { tmp[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    char out[10];
    for (size_t i = 0; i < n; ++i) out[i] = tmp[n - 1 - i];
    ws_put(w, out, n);
}

static void ws_key(ws_writer* w, uint8_t field, const char* value) {
    ws_puts(w, ws_keys[field]);
    if (value && *value) { ws_puts(w, " = "); ws_puts(w, value); ws_puts(w, "\n"); }
    else if (value) ws_puts(w, " =\n");
    else ws_puts(w, " = ");
}

static void ws_key_u(ws_writer* w, uint8_t field, uint32_t v) {
    ws_key(w, field, 0);
    ws_putu(w, v);
    ws_puts(w, "\n");
}

int32_t ws_config_format(const ws_config* c, char* out, size_t cap) {
    int32_t r = ws_config_validate(c, 0);
    if (r) return r;
    if (!out || cap == 0) return WS_E_TOO_LONG;
    ws_writer w = { out, 0, cap, 0 };
    ws_key(&w, WS_F_FORMAT, 0);
    ws_puts(&w, WS_CONFIG_FORMAT_NAME " ");
    ws_putu(&w, WS_CONFIG_VERSION);
    ws_puts(&w, "\n");
    ws_key(&w, WS_F_ROOT, c->root);
    ws_key(&w, WS_F_LISTEN, 0);
    for (int i = 3; i >= 0; --i) {
        ws_putu(&w, (c->listen_addr >> (8 * i)) & 0xFFu);
        if (i) ws_puts(&w, ".");
    }
    ws_puts(&w, "\n");
    static const char* const expose[] = { "loopback", "lan", "all" };
    ws_key(&w, WS_F_EXPOSE, expose[c->expose]);
    ws_key(&w, WS_F_PRIVILEGED, c->privileged_ports ? "allow" : "deny");
    ws_key(&w, WS_F_HTTP, c->http_enabled ? "on" : "off");
    ws_key_u(&w, WS_F_HTTP_PORT, c->http_port);
    ws_key(&w, WS_F_HTTPS, c->https_enabled ? "on" : "off");
    ws_key_u(&w, WS_F_HTTPS_PORT, c->https_port);
    ws_key(&w, WS_F_TLS_MIN, "1.3");
    ws_key(&w, WS_F_CERTIFICATE, c->certificate);
    ws_key_u(&w, WS_F_MAX_CONNECTIONS, c->max_connections);
    ws_key_u(&w, WS_F_BUFFER, c->buffer_bytes);
    ws_key_u(&w, WS_F_REQUEST_LINE, c->request_line_max);
    ws_key_u(&w, WS_F_HEADER_BYTES, c->header_bytes_max);
    ws_key_u(&w, WS_F_HEADER_COUNT, c->header_count_max);
    ws_key_u(&w, WS_F_HEADER_TIMEOUT, c->header_timeout_ms);
    ws_key_u(&w, WS_F_SEND_TIMEOUT, c->send_timeout_ms);
    ws_key_u(&w, WS_F_FILE_BYTES, c->file_bytes_max);
    ws_key(&w, WS_F_HANDLERS, 0);
    for (uint8_t i = 0; i < c->handler_count; ++i) {
        if (i) ws_puts(&w, ",");
        ws_puts(&w, c->handlers[i]);
    }
    ws_puts(&w, "\n");
    for (uint8_t i = 0; i < c->route_count; ++i) {
        const ws_route* r = &c->routes[i];
        ws_key(&w, WS_F_ROUTE, 0);
        ws_puts(&w, r->prefix);
        ws_puts(&w, " ");
        ws_puts(&w, r->handler);
        ws_puts(&w, " ");
        for (uint8_t k = 0; k < r->ext_count; ++k) {
            if (k) ws_puts(&w, ",");
            ws_puts(&w, r->ext[k]);
        }
        ws_puts(&w, "\n");
    }
    if (w.full) return WS_E_TOO_LONG;
    out[w.n] = 0;
    return (int32_t)w.n;
}

/* ---- IPC record ----
 * offset size
 *   0     4  "KWSC"
 *   4     2  version (1)
 *   6     2  record size (344)
 *   8   128  root, NUL padded
 * 136     4  listen address
 * 140     1  expose      141 1 http   142 1 https   143 1 privileged ports
 * 144     2  http port   146 2 https port   148 2 TLS minimum
 * 150    32  certificate name, NUL padded
 * 182    32  max connections, buffer, request line, header bytes,
 *            header count, header timeout, send timeout, file bytes (u32 each)
 * 214     1  handler count
 * 215   128  8 handler ids of 16 bytes, NUL padded
 * 343     1  route count
 * 344   968  8 routes of 121 bytes: prefix 64, handler id 16, extension
 *            count 1, 4 extensions of 10 (all NUL padded; unused routes zero)
 * 1312    4  reserved, 0
 */
enum {
    WO_ROOT = 8, WO_ADDR = 136, WO_EXPOSE = 140, WO_HTTP = 141, WO_HTTPS = 142, WO_PRIV = 143,
    WO_HTTP_PORT = 144, WO_HTTPS_PORT = 146, WO_TLS = 148, WO_CERT = 150, WO_LIMITS = 182,
    WO_HCOUNT = 214, WO_HANDLERS = 215, WO_RCOUNT = 343, WO_ROUTES = 344, WO_RESERVED = 1312,
    WR_PREFIX = 0, WR_HANDLER = 64, WR_EXT_COUNT = 80, WR_EXTS = 81, WR_SIZE = 121
};
_Static_assert(WO_RESERVED + 4 == WS_CONFIG_WIRE_SIZE, "IPC record layout");
_Static_assert(WO_HANDLERS + WS_CONFIG_HANDLERS * (WS_HANDLER_ID_MAX + 1) == WO_RCOUNT, "handler block");
_Static_assert(WO_ROUTES + WS_ROUTES_MAX * WR_SIZE == WO_RESERVED, "route block");
_Static_assert(WR_HANDLER == WS_ROUTE_PREFIX_MAX + 1 && WR_EXT_COUNT == WR_HANDLER + WS_HANDLER_ID_MAX + 1 &&
               WR_SIZE == WR_EXTS + WS_ROUTE_EXTS * (WS_EXT_MAX + 1), "route slot");
_Static_assert(WO_ROOT + WS_ROOT_MAX + 1 == WO_ADDR && WO_CERT + WS_NAME_MAX + 1 == WO_LIMITS, "strings");

static void ws_le16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void ws_le32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t ws_rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t ws_rd32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* copies a NUL-padded string field; the stored string has no NUL inside and
 * the rest of the field must be zero, so one configuration has one encoding */
static int ws_rd_string(char* dst, const uint8_t* src, size_t field) {
    size_t n = 0;
    while (n < field && src[n]) ++n;
    if (n == field) return 0;
    for (size_t i = n; i < field; ++i)
        if (src[i]) return 0;
    ws_zero(dst, field);
    ws_copy(dst, src, n);
    return 1;
}

static void ws_wr_string(uint8_t* dst, const char* src, size_t field) {
    const size_t n = ws_strnlen(src, field - 1);
    ws_zero(dst, field);
    ws_copy(dst, src, n);
}

int32_t ws_config_encode(const ws_config* c, uint8_t out[WS_CONFIG_WIRE_SIZE]) {
    int32_t r = ws_config_validate(c, 0);
    if (r) return r;
    ws_zero(out, WS_CONFIG_WIRE_SIZE);
    out[0] = 'K'; out[1] = 'W'; out[2] = 'S'; out[3] = 'C';
    ws_le16(out + 4, WS_CONFIG_VERSION);
    ws_le16(out + 6, WS_CONFIG_WIRE_SIZE);
    ws_wr_string(out + WO_ROOT, c->root, WS_ROOT_MAX + 1);
    ws_le32(out + WO_ADDR, c->listen_addr);
    out[WO_EXPOSE] = c->expose;
    out[WO_HTTP] = c->http_enabled;
    out[WO_HTTPS] = c->https_enabled;
    out[WO_PRIV] = c->privileged_ports;
    ws_le16(out + WO_HTTP_PORT, c->http_port);
    ws_le16(out + WO_HTTPS_PORT, c->https_port);
    ws_le16(out + WO_TLS, c->tls_min);
    ws_wr_string(out + WO_CERT, c->certificate, WS_NAME_MAX + 1);
    const uint32_t lim[8] = {
        c->max_connections, c->buffer_bytes, c->request_line_max, c->header_bytes_max,
        c->header_count_max, c->header_timeout_ms, c->send_timeout_ms, c->file_bytes_max,
    };
    for (int i = 0; i < 8; ++i) ws_le32(out + WO_LIMITS + 4 * i, lim[i]);
    out[WO_HCOUNT] = c->handler_count;
    for (uint8_t i = 0; i < c->handler_count; ++i)
        ws_wr_string(out + WO_HANDLERS + (WS_HANDLER_ID_MAX + 1) * i, c->handlers[i], WS_HANDLER_ID_MAX + 1);
    out[WO_RCOUNT] = c->route_count;
    for (uint8_t i = 0; i < c->route_count; ++i) {
        uint8_t* slot = out + WO_ROUTES + WR_SIZE * i;
        const ws_route* r = &c->routes[i];
        ws_wr_string(slot + WR_PREFIX, r->prefix, WS_ROUTE_PREFIX_MAX + 1);
        ws_wr_string(slot + WR_HANDLER, r->handler, WS_HANDLER_ID_MAX + 1);
        slot[WR_EXT_COUNT] = r->ext_count;
        for (uint8_t k = 0; k < r->ext_count; ++k)
            ws_wr_string(slot + WR_EXTS + (WS_EXT_MAX + 1) * k, r->ext[k], WS_EXT_MAX + 1);
    }
    return WS_OK;
}

int32_t ws_config_decode(const uint8_t* in, size_t length, ws_config* out, ws_diag* d) {
    if (!in || !out) return ws_diag_set(d, WS_E_INVALID, WS_F_NONE, 0);
    if (length < 8 || in[0] != 'K' || in[1] != 'W' || in[2] != 'S' || in[3] != 'C')
        return ws_diag_set(d, WS_E_FORMAT, WS_F_FORMAT, 0);
    if (ws_rd16(in + 4) != WS_CONFIG_VERSION) return ws_diag_set(d, WS_E_VERSION, WS_F_FORMAT, 0);
    if (ws_rd16(in + 6) != WS_CONFIG_WIRE_SIZE || length != WS_CONFIG_WIRE_SIZE)
        return ws_diag_set(d, WS_E_FORMAT, WS_F_FORMAT, 0);
    for (size_t i = WO_RESERVED; i < WS_CONFIG_WIRE_SIZE; ++i)
        if (in[i]) return ws_diag_set(d, WS_E_FORMAT, WS_F_FORMAT, 0);
    ws_config c;
    ws_zero(&c, sizeof c);
    c.version = WS_CONFIG_VERSION;
    if (!ws_rd_string(c.root, in + WO_ROOT, WS_ROOT_MAX + 1)) return ws_diag_set(d, WS_E_INVALID, WS_F_ROOT, 0);
    c.listen_addr = ws_rd32(in + WO_ADDR);
    c.expose = in[WO_EXPOSE];
    c.http_enabled = in[WO_HTTP];
    c.https_enabled = in[WO_HTTPS];
    c.privileged_ports = in[WO_PRIV];
    c.http_port = ws_rd16(in + WO_HTTP_PORT);
    c.https_port = ws_rd16(in + WO_HTTPS_PORT);
    c.tls_min = ws_rd16(in + WO_TLS);
    if (!ws_rd_string(c.certificate, in + WO_CERT, WS_NAME_MAX + 1))
        return ws_diag_set(d, WS_E_INVALID, WS_F_CERTIFICATE, 0);
    uint32_t* const lim[8] = {
        &c.max_connections, &c.buffer_bytes, &c.request_line_max, &c.header_bytes_max,
        &c.header_count_max, &c.header_timeout_ms, &c.send_timeout_ms, &c.file_bytes_max,
    };
    for (int i = 0; i < 8; ++i) *lim[i] = ws_rd32(in + WO_LIMITS + 4 * i);
    c.handler_count = in[WO_HCOUNT];
    if (c.handler_count > WS_CONFIG_HANDLERS) return ws_diag_set(d, WS_E_HANDLER, WS_F_HANDLERS, 0);
    for (uint8_t i = 0; i < WS_CONFIG_HANDLERS; ++i) {
        const uint8_t* slot = in + WO_HANDLERS + (WS_HANDLER_ID_MAX + 1) * i;
        if (i < c.handler_count) {
            if (!ws_rd_string(c.handlers[i], slot, WS_HANDLER_ID_MAX + 1))
                return ws_diag_set(d, WS_E_HANDLER, WS_F_HANDLERS, 0);
        } else {
            for (size_t k = 0; k < WS_HANDLER_ID_MAX + 1u; ++k)
                if (slot[k]) return ws_diag_set(d, WS_E_FORMAT, WS_F_HANDLERS, 0);
        }
    }
    c.route_count = in[WO_RCOUNT];
    if (c.route_count > WS_ROUTES_MAX) return ws_diag_set(d, WS_E_HANDLER, WS_F_ROUTE, 0);
    for (uint8_t i = 0; i < WS_ROUTES_MAX; ++i) {
        const uint8_t* slot = in + WO_ROUTES + WR_SIZE * i;
        if (i >= c.route_count) {
            for (size_t k = 0; k < WR_SIZE; ++k)
                if (slot[k]) return ws_diag_set(d, WS_E_FORMAT, WS_F_ROUTE, 0);
            continue;
        }
        ws_route* rt = &c.routes[i];
        if (!ws_rd_string(rt->prefix, slot + WR_PREFIX, WS_ROUTE_PREFIX_MAX + 1) ||
            !ws_rd_string(rt->handler, slot + WR_HANDLER, WS_HANDLER_ID_MAX + 1))
            return ws_diag_set(d, WS_E_INVALID, WS_F_ROUTE, 0);
        rt->ext_count = slot[WR_EXT_COUNT];
        if (rt->ext_count > WS_ROUTE_EXTS) return ws_diag_set(d, WS_E_INVALID, WS_F_ROUTE, 0);
        for (uint8_t k = 0; k < WS_ROUTE_EXTS; ++k) {
            const uint8_t* e = slot + WR_EXTS + (WS_EXT_MAX + 1) * k;
            if (k < rt->ext_count) {
                if (!ws_rd_string(rt->ext[k], e, WS_EXT_MAX + 1)) return ws_diag_set(d, WS_E_INVALID, WS_F_ROUTE, 0);
            } else {
                for (size_t b = 0; b < WS_EXT_MAX + 1u; ++b)
                    if (e[b]) return ws_diag_set(d, WS_E_FORMAT, WS_F_ROUTE, 0);
            }
        }
    }
    int32_t r = ws_config_validate(&c, d);
    if (r) return r;
    ws_copy(out, &c, sizeof c);
    return WS_OK;
}
