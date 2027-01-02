/* HTTP/1.1 server parser and responses (ws_http.h). Freestanding. */
#include "ws_http.h"

enum {
    S_START, S_LEAD_LF, S_METHOD, S_TARGET, S_PATH, S_QUERY, S_VERSION, S_LINE_LF,
    S_FIELD, S_END_LF, S_NAME, S_OWS, S_VALUE, S_FIELD_LF
};

enum { N_OTHER = 0, N_HOST = 1, N_LENGTH = 2, N_TRANSFER = 3 };

static void ws_h_zero(void* p, size_t n) {
    volatile uint8_t* b = (volatile uint8_t*)p;
    while (n--) *b++ = 0;
}

static int ws_alnum(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

/* token characters (RFC 9110 5.6.2) */
static int ws_tchar(unsigned char c) {
    if (ws_alnum(c)) return 1;
    switch (c) {
    case '!': case '#': case '$': case '%': case '&': case '\'': case '*': case '+':
    case '-': case '.': case '^': case '_': case '`': case '|': case '~':
        return 1;
    default:
        return 0;
    }
}

/* pchar without pct-encoded (RFC 3986): unreserved, sub-delims, ':' '@' */
static int ws_pchar(unsigned char c) {
    if (ws_alnum(c)) return 1;
    switch (c) {
    case '-': case '.': case '_': case '~':
    case '!': case '$': case '&': case '\'': case '(': case ')': case '*': case '+':
    case ',': case ';': case '=': case ':': case '@':
        return 1;
    default:
        return 0;
    }
}

static int ws_hex(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Host: reg-name, IPv4, [IPv6] and an optional :port (RFC 3986 3.2.2) */
static int ws_host_char(unsigned char c) {
    if (ws_alnum(c)) return 1;
    switch (c) {
    case '-': case '.': case '_': case '~': case '!': case '$': case '&': case '\'':
    case '(': case ')': case '*': case '+': case ',': case ';': case '=': case '%':
    case ':': case '[': case ']':
        return 1;
    default:
        return 0;
    }
}

void ws_http_limits_from(const ws_config* c, ws_http_limits* out) {
    if (!out) return;
    out->request_line_max = c ? c->request_line_max : WS_REQUEST_LINE_DEF;
    out->header_bytes_max = c ? c->header_bytes_max : WS_HEADER_BYTES_DEF;
    out->header_count_max = c ? c->header_count_max : WS_HEADER_COUNT_DEF;
}

void ws_http_begin(ws_http_parser* p, const ws_http_limits* limits, uint8_t secure) {
    if (!p) return;
    ws_h_zero(p, sizeof *p);
    if (limits) p->limits = *limits;
    else ws_http_limits_from(0, &p->limits);
    p->secure = secure ? 1 : 0;
    p->state = S_START;
    p->phase = WS_HP_READING;
}

static int ws_same(const char* a, size_t n, const char* lit) {
    size_t i = 0;
    for (; i < n; ++i)
        if (!lit[i] || a[i] != lit[i]) return 0;
    return lit[i] == 0;
}

/* One byte of the request line. A target byte must leave room for the rest
 * of the line (" HTTP/1.1", 9 bytes, or 8 after the space): a target that
 * does not is too long (414), wherever the line would have ended. A limit
 * met in the method is a malformed line (400). */
static int32_t ws_line_byte(ws_http_parser* p, int in_target, unsigned char c) {
    const uint32_t rest = in_target ? (c == ' ' ? 8u : 9u) : 0u;
    if (++p->line_bytes + rest > p->limits.request_line_max) return in_target ? WS_E_TOO_LONG : WS_E_INVALID;
    return WS_E_AGAIN;
}

static int32_t ws_path_append(ws_http_parser* p, unsigned char c) {
    if (p->path_length == WS_PATH_MAX) return WS_E_TOO_LONG;
    p->path[p->path_length++] = (char)c;
    return WS_E_AGAIN;
}

static int32_t ws_query_append(ws_http_parser* p, unsigned char c) {
    if (p->query_length == WS_QUERY_MAX) return WS_E_TOO_LONG;
    p->query[p->query_length++] = (char)c;
    return WS_E_AGAIN;
}

static void ws_field_start(ws_http_parser* p) {
    p->name_length = 0;
    p->name_kind = N_OTHER;
    p->length_digits = p->length_nonzero = p->length_bad = p->length_trailing = 0;
}

static void ws_name_done(ws_http_parser* p) {
    const size_t n = p->name_length;
    if (n > sizeof p->name - 1) p->name_kind = N_OTHER;
    else if (ws_same(p->name, n, "host")) p->name_kind = N_HOST;
    else if (ws_same(p->name, n, "content-length")) p->name_kind = N_LENGTH;
    else if (ws_same(p->name, n, "transfer-encoding")) p->name_kind = N_TRANSFER;
    else p->name_kind = N_OTHER;
    if (p->name_kind == N_HOST) {
        /* a second Host is refused at the end of its line */
        if (p->host_count == 0) p->host_length = 0;
    }
}

static int32_t ws_value_byte(ws_http_parser* p, unsigned char c) {
    switch (p->name_kind) {
    case N_HOST:
        if (p->host_count) return WS_E_AGAIN;       /* refused at the end of the line */
        if (p->host_length == WS_HTTP_HOST_MAX) return WS_E_INVALID;
        p->host[p->host_length++] = (char)c;
        return WS_E_AGAIN;
    case N_LENGTH:
        if (c == ' ' || c == '\t') {
            if (p->length_digits) p->length_trailing = 1;
        } else if (c >= '0' && c <= '9' && !p->length_trailing) {
            if (p->length_digits < 255) ++p->length_digits;
            if (c != '0') p->length_nonzero = 1;
        } else {
            p->length_bad = 1;
        }
        return WS_E_AGAIN;
    default:
        return WS_E_AGAIN;
    }
}

static int32_t ws_field_done(ws_http_parser* p) {
    switch (p->name_kind) {
    case N_HOST: {
        if (++p->host_count > 1) return WS_E_INVALID;
        while (p->host_length && (p->host[p->host_length - 1] == ' ' || p->host[p->host_length - 1] == '\t'))
            --p->host_length;
        if (p->host_length == 0) return WS_E_INVALID;
        for (uint16_t i = 0; i < p->host_length; ++i)
            if (!ws_host_char((unsigned char)p->host[i])) return WS_E_INVALID;
        p->host[p->host_length] = 0;
        return WS_E_AGAIN;
    }
    case N_LENGTH:
        /* no request body: exactly one Content-Length, and it is 0 */
        if (++p->length_count > 1) return WS_E_INVALID;
        if (p->length_bad || !p->length_digits || p->length_nonzero) return WS_E_INVALID;
        return WS_E_AGAIN;
    case N_TRANSFER:
        return WS_E_INVALID;
    default:
        return WS_E_AGAIN;
    }
}

static int32_t ws_step(ws_http_parser* p, unsigned char c) {
    int32_t r;
    if (p->state >= S_FIELD && ++p->header_bytes > p->limits.header_bytes_max) return WS_E_HEADERS;
    switch (p->state) {
    case S_START:
        if (c == '\r' && !p->lead_seen) {   /* RFC 9112 2.2: one empty line may precede */
            p->lead_seen = 1;
            p->state = S_LEAD_LF;
            return WS_E_AGAIN;
        }
        if (!ws_tchar(c)) return WS_E_INVALID;
        p->state = S_METHOD;
        /* fall through */
    case S_METHOD:
        if ((r = ws_line_byte(p, 0, c)) != WS_E_AGAIN) return r;
        if (c == ' ') {
            if (p->method_length == 0) return WS_E_INVALID;
            p->state = S_TARGET;
            return WS_E_AGAIN;
        }
        if (!ws_tchar(c) || p->method_length == WS_HTTP_METHOD_MAX) return WS_E_INVALID;
        p->method_text[p->method_length++] = (char)c;
        return WS_E_AGAIN;
    case S_LEAD_LF:
        if (c != '\n') return WS_E_INVALID;
        p->state = S_START;
        return WS_E_AGAIN;
    case S_TARGET:
        if ((r = ws_line_byte(p, 1, c)) != WS_E_AGAIN) return r;
        if (c != '/') return WS_E_INVALID;  /* origin-form only */
        p->path[0] = '/';
        p->path_length = 1;
        p->state = S_PATH;
        return WS_E_AGAIN;
    case S_PATH:
        if ((r = ws_line_byte(p, 1, c)) != WS_E_AGAIN) return r;
        if (p->pct == 1) {
            const int h = ws_hex(c);
            if (h < 0) return WS_E_INVALID;
            p->pct_high = (uint8_t)h;
            p->pct = 2;
            return WS_E_AGAIN;
        }
        if (p->pct == 2) {
            const int h = ws_hex(c);
            if (h < 0) return WS_E_INVALID;
            const unsigned char b = (unsigned char)((p->pct_high << 4) | h);
            p->pct = 0;
            /* one meaning only: no encoded separator, NUL or control */
            if (b < 0x20 || b == 0x7F || b == '/') return WS_E_INVALID;
            return ws_path_append(p, b);
        }
        if (c == ' ') { p->state = S_VERSION; return WS_E_AGAIN; }
        if (c == '%') { p->pct = 1; return WS_E_AGAIN; }
        if (c == '?') { p->has_query = 1; p->state = S_QUERY; return WS_E_AGAIN; }
        if (c == '/' || ws_pchar(c)) return ws_path_append(p, c);
        return WS_E_INVALID;
    case S_QUERY:
        if ((r = ws_line_byte(p, 1, c)) != WS_E_AGAIN) return r;
        if (p->pct) {
            if (ws_hex(c) < 0) return WS_E_INVALID;
            p->pct = p->pct == 1 ? 2 : 0;
            return ws_query_append(p, c);
        }
        if (c == ' ') { p->state = S_VERSION; return WS_E_AGAIN; }
        if (c == '%') { p->pct = 1; return ws_query_append(p, c); }
        if (c == '/' || c == '?' || ws_pchar(c)) return ws_query_append(p, c);
        return WS_E_INVALID;
    case S_VERSION:
        if (c == '\r') {
            if (p->version_length != 8 || !ws_same(p->version, 7, "HTTP/1.") ||
                p->version[7] < '0' || p->version[7] > '9')
                return WS_E_INVALID;
            p->version_minor = (uint8_t)(p->version[7] - '0');
            p->state = S_LINE_LF;
            return WS_E_AGAIN;
        }
        if ((r = ws_line_byte(p, 0, c)) != WS_E_AGAIN) return r;
        if (p->version_length == 8) return WS_E_INVALID;
        p->version[p->version_length++] = (char)c;
        return WS_E_AGAIN;
    case S_LINE_LF:
        if (c != '\n') return WS_E_INVALID;
        if (ws_same(p->method_text, p->method_length, "GET")) p->method = WS_METHOD_GET;
        else if (ws_same(p->method_text, p->method_length, "HEAD")) p->method = WS_METHOD_HEAD;
        else return WS_E_METHOD;
        p->state = S_FIELD;
        return WS_E_AGAIN;
    case S_FIELD:
        if (c == '\r') { p->state = S_END_LF; return WS_E_AGAIN; }
        /* whitespace here is obsolete folding or a header hidden by it */
        if (!ws_tchar(c)) return WS_E_INVALID;
        if (++p->header_count > p->limits.header_count_max) return WS_E_HEADERS;
        ws_field_start(p);
        p->state = S_NAME;
        /* fall through */
    case S_NAME:
        if (c == ':') {
            ws_name_done(p);
            p->state = S_OWS;
            return WS_E_AGAIN;
        }
        if (!ws_tchar(c)) return WS_E_INVALID;     /* also a space before ':' */
        if (p->name_length < sizeof p->name - 1)
            p->name[p->name_length] = (char)((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
        if (p->name_length < 0xFFFF) ++p->name_length;
        return WS_E_AGAIN;
    case S_OWS:
        if (c == ' ' || c == '\t') return WS_E_AGAIN;
        p->state = S_VALUE;
        /* fall through */
    case S_VALUE:
        if (c == '\r') { p->state = S_FIELD_LF; return WS_E_AGAIN; }
        if (!(c == '\t' || c == ' ' || (c >= 0x21 && c != 0x7F))) return WS_E_INVALID;
        return ws_value_byte(p, c);
    case S_FIELD_LF:
        if (c != '\n') return WS_E_INVALID;
        if ((r = ws_field_done(p)) != WS_E_AGAIN) return r;
        p->state = S_FIELD;
        return WS_E_AGAIN;
    case S_END_LF:
        if (c != '\n') return WS_E_INVALID;
        if (p->host_count != 1) return WS_E_INVALID;
        return WS_OK;
    default:
        return WS_E_STATE;
    }
}

static int32_t ws_finish(ws_http_parser* p, int32_t result) {
    p->result = result;
    p->phase = result == WS_OK ? WS_HP_DONE : WS_HP_FAILED;
    return result;
}

int32_t ws_http_feed(ws_http_parser* p, const void* data, uint32_t length, uint32_t* used) {
    if (used) *used = 0;
    if (!p || !used || (!data && length)) return WS_E_INVALID;
    if (p->phase != WS_HP_READING) return p->result;
    const unsigned char* b = (const unsigned char*)data;
    for (uint32_t i = 0; i < length; ++i) {
        const int32_t r = ws_step(p, b[i]);
        if (r != WS_E_AGAIN) {
            p->consumed += i + 1;
            *used = i + 1;
            return ws_finish(p, r);
        }
    }
    p->consumed += length;
    *used = length;
    return WS_E_AGAIN;
}

int32_t ws_http_end_of_input(ws_http_parser* p) {
    if (!p) return WS_E_INVALID;
    if (p->phase != WS_HP_READING) return p->result;
    return ws_finish(p, p->consumed == 0 ? WS_E_CANCELLED : WS_E_INVALID);
}

int32_t ws_http_expire(ws_http_parser* p) {
    if (!p) return WS_E_INVALID;
    if (p->phase != WS_HP_READING) return p->result;
    return ws_finish(p, WS_E_TIMEOUT);
}

int32_t ws_http_request(const ws_http_parser* p, ws_request* out) {
    if (!p || !out) return WS_E_INVALID;
    if (p->phase != WS_HP_DONE) return WS_E_STATE;
    return ws_request_init(out, p->method, p->secure, p->path, p->path_length,
                           p->has_query ? p->query : 0, p->query_length);
}

uint16_t ws_http_request_status(int32_t result) {
    switch (result) {
    case WS_OK: case WS_E_CANCELLED: return 0;
    case WS_E_METHOD: return 405;
    case WS_E_TIMEOUT: return 408;
    case WS_E_TOO_LONG: return 414;
    case WS_E_HEADERS: return 431;
    default: return 400;
    }
}

const char* ws_http_reason(uint16_t status) {
    switch (status) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 414: return "URI Too Long";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return 0;
    }
}

/* ---- responses ---- */

typedef struct ws_out {
    char* p;
    size_t cap, n;
    int over;
} ws_out;

static void ws_put(ws_out* o, const char* s) {
    for (; *s; ++s) {
        if (o->n + 1 >= o->cap) { o->over = 1; return; }   /* keep room for NUL */
        o->p[o->n++] = *s;
    }
}

/* v / d for d < 2^24, with 32-bit operations only: i386 Ring 3 has no
 * libgcc (__udivdi3), so no 64-bit division may appear in the engine. */
static uint64_t ws_div_small(uint64_t v, uint32_t d, uint32_t* rem) {
    uint64_t q = 0;
    uint32_t r = 0;
    for (int shift = 56; shift >= 0; shift -= 8) {
        r = (r << 8) | (uint32_t)((v >> shift) & 0xFFu);
        q = (q << 8) | (r / d);
        r %= d;
    }
    if (rem) *rem = r;
    return q;
}

static void ws_put_u64(ws_out* o, uint64_t v) {
    char d[21];
    int i = 20;
    d[i] = 0;
    do {
        uint32_t digit;
        v = ws_div_small(v, 10u, &digit);
        d[--i] = (char)('0' + digit);
    } while (v);
    ws_put(o, d + i);
}

static void ws_put_n(char* out, unsigned v, int digits) {
    while (digits--) { out[digits] = (char)('0' + v % 10u); v /= 10u; }
}

int32_t ws_http_format_date(int64_t utc, char out[WS_HTTP_DATE_LEN + 1]) {
    if (!out) return WS_E_INVALID;
    if (utc < 0 || utc > 253402300799LL) return WS_E_RANGE;     /* 9999-12-31T23:59:59 */
    static const char days[] = "ThuFriSatSunMonTueWed";     /* 1970-01-01 was a Thursday */
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    uint32_t secs;
    const uint32_t day = (uint32_t)ws_div_small((uint64_t)utc, 86400u, &secs);  /* < 2932897 */
    /* civil from days (H. Hinnant), all in 32 bits for these dates */
    const uint32_t z = day + 719468u;
    const uint32_t era = z / 146097u;
    const uint32_t doe = z - era * 146097u;
    const uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    const uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    const uint32_t mp = (5u * doy + 2u) / 153u;
    const uint32_t d = doy - (153u * mp + 2u) / 5u + 1u;
    const uint32_t m = mp < 10u ? mp + 3u : mp - 9u;
    const uint32_t y = yoe + era * 400u + (m <= 2u);
    const uint32_t w = day % 7u;
    out[0] = days[w * 3]; out[1] = days[w * 3 + 1]; out[2] = days[w * 3 + 2];
    out[3] = ','; out[4] = ' ';
    ws_put_n(out + 5, d, 2);
    out[7] = ' ';
    out[8] = months[(m - 1) * 3]; out[9] = months[(m - 1) * 3 + 1]; out[10] = months[(m - 1) * 3 + 2];
    out[11] = ' ';
    ws_put_n(out + 12, y, 4);
    out[16] = ' ';
    ws_put_n(out + 17, secs / 3600, 2);
    out[19] = ':';
    ws_put_n(out + 20, secs / 60 % 60, 2);
    out[22] = ':';
    ws_put_n(out + 23, secs % 60, 2);
    out[25] = ' '; out[26] = 'G'; out[27] = 'M'; out[28] = 'T';
    out[WS_HTTP_DATE_LEN] = 0;
    return WS_OK;
}

static void ws_status_line(ws_out* o, uint16_t status, int has_date, int64_t utc) {
    ws_put(o, "HTTP/1.1 ");
    ws_put_u64(o, status);
    ws_put(o, " ");
    ws_put(o, ws_http_reason(status));
    ws_put(o, "\r\n");
    char date[WS_HTTP_DATE_LEN + 1];
    if (has_date && ws_http_format_date(utc, date) == WS_OK) {
        ws_put(o, "Date: ");
        ws_put(o, date);
        ws_put(o, "\r\n");
    }
}

/* every response: one request per connection, and no guessing of types */
static void ws_common_headers(ws_out* o) {
    ws_put(o, "Connection: close\r\n"
              "X-Content-Type-Options: nosniff\r\n"
              "X-Frame-Options: SAMEORIGIN\r\n"
              "Referrer-Policy: no-referrer\r\n");
}

static int32_t ws_out_end(ws_out* o) {
    if (o->over || o->n > 0x7FFFFFFFu) {
        if (o->cap) o->p[0] = 0;
        return WS_E_TOO_LONG;
    }
    o->p[o->n] = 0;
    return (int32_t)o->n;
}

static const char* ws_type_name(uint8_t type) {
    switch (type) {
    case WS_CT_HTML: return "text/html; charset=utf-8";
    case WS_CT_CSS: return "text/css; charset=utf-8";
    case WS_CT_TEXT: return "text/plain; charset=utf-8";
    default: return 0;
    }
}

int32_t ws_http_write_head(uint8_t content_type, uint64_t content_length,
                           int has_date, int64_t utc, char* out, size_t cap) {
    if (!out || cap == 0) return WS_E_INVALID;
    const char* type = ws_type_name(content_type);
    if (!type) return WS_E_INVALID;
    ws_out o = { out, cap, 0, 0 };
    ws_status_line(&o, 200, has_date, utc);
    ws_put(&o, "Content-Type: ");
    ws_put(&o, type);
    ws_put(&o, "\r\nContent-Length: ");
    ws_put_u64(&o, content_length);
    ws_put(&o, "\r\n");
    ws_common_headers(&o);
    ws_put(&o, "\r\n");
    return ws_out_end(&o);
}

int32_t ws_http_write_error(uint16_t status, uint8_t method,
                            int has_date, int64_t utc, char* out, size_t cap) {
    if (!out || cap == 0) return WS_E_INVALID;
    const char* reason = ws_http_reason(status);
    if (!reason || status < 400) return WS_E_INVALID;
    /* the body: "<status> <reason>\n", fixed text only */
    uint64_t body = 3 + 1 + 1;
    for (const char* s = reason; *s; ++s) ++body;
    ws_out o = { out, cap, 0, 0 };
    ws_status_line(&o, status, has_date, utc);
    ws_put(&o, "Content-Type: text/plain; charset=utf-8\r\nContent-Length: ");
    ws_put_u64(&o, body);
    ws_put(&o, "\r\n");
    if (status == 405) ws_put(&o, "Allow: GET, HEAD\r\n");
    if (status == 503) ws_put(&o, "Retry-After: 1\r\n");     /* busy: a short wait helps */
    ws_put(&o, "Cache-Control: no-store\r\n"
               "Content-Security-Policy: default-src 'none'\r\n");
    ws_common_headers(&o);
    ws_put(&o, "\r\n");
    if (method != WS_METHOD_HEAD) {
        ws_put_u64(&o, status);
        ws_put(&o, " ");
        ws_put(&o, reason);
        ws_put(&o, "\n");
    }
    return ws_out_end(&o);
}

int32_t ws_http_exchange_head(const ws_exchange* x, int has_date, int64_t utc,
                              char* out, size_t cap) {
    if (!x) return WS_E_INVALID;
    if (x->result == WS_OK && (x->state == WS_X_STREAMING || x->state == WS_X_DONE))
        return ws_http_write_head(x->head.content_type, x->head.content_length, has_date, utc, out, cap);
    return ws_http_write_error(ws_http_status(x->result), x->method, has_date, utc, out, cap);
}
