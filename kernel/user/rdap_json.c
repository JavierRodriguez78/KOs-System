/* RDAP answers for ipinfo (rdap_json.h). A JSON tokenizer in the manner of
   jsmn: fixed tokens, strict syntax, bounded depth; then the few members
   ipinfo shows, read from the tokens. */
#include "rdap_json.h"

enum { T_OBJECT = 1, T_ARRAY, T_STRING, T_PRIMITIVE };
typedef struct {
    uint8_t type;
    int32_t start, end;           /* string tokens: the bytes between the quotes */
    int32_t parent;
} token;

static token toks[RDAP_TOKENS];
static int32_t ntoks;

/* --------------------------------------------------------------- tokenizer */

static int is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static int is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

static int32_t add(uint8_t type, int32_t start, int32_t parent) {
    if (ntoks >= RDAP_TOKENS) return -1;
    toks[ntoks].type = type;
    toks[ntoks].start = start;
    toks[ntoks].end = -1;
    toks[ntoks].parent = parent;
    return ntoks++;
}

/* Strict JSON: one value, objects with string keys, no trailing commas */
static int tokenize(const char *s, size_t len) {
    int32_t parent = -1, depth = 0;
    /* What may come next: 0 a value, 1 a ',' or the close, 2 a key, 3 a ':' */
    int expect = 0;
    int done = 0;
    ntoks = 0;
    if (len > 0x7fffffff) return RDAP_E_LIMIT;
    for (size_t i = 0; i < len; ++i) {
        const char c = s[i];
        if (is_space(c)) continue;
        if (done) return RDAP_E_SYNTAX;
        if (c == '{' || c == '[') {
            if (expect != 0) return RDAP_E_SYNTAX;
            if (++depth > RDAP_DEPTH) return RDAP_E_LIMIT;
            const int32_t t = add(c == '{' ? T_OBJECT : T_ARRAY, (int32_t)i, parent);
            if (t < 0) return RDAP_E_LIMIT;
            parent = t;
            expect = c == '{' ? 2 : 0;
            /* an empty one closes at once */
            size_t j = i + 1;
            while (j < len && is_space(s[j])) ++j;
            if (j < len && s[j] == (c == '{' ? '}' : ']')) {
                toks[t].end = (int32_t)j + 1;
                parent = toks[t].parent;
                --depth;
                i = j;
                expect = 1;
                if (parent < 0) done = 1;
            }
            continue;
        }
        if (c == '}' || c == ']') {
            if (expect != 1 || parent < 0 || toks[parent].type != (c == '}' ? T_OBJECT : T_ARRAY))
                return RDAP_E_SYNTAX;
            toks[parent].end = (int32_t)i + 1;
            parent = toks[parent].parent;
            --depth;
            expect = 1;
            if (parent < 0) done = 1;
            continue;
        }
        if (c == ',') {
            if (expect != 1 || parent < 0) return RDAP_E_SYNTAX;
            expect = toks[parent].type == T_OBJECT ? 2 : 0;
            continue;
        }
        if (c == ':') {
            if (expect != 3) return RDAP_E_SYNTAX;
            expect = 0;
            continue;
        }
        if (c == '"') {
            if (expect != 0 && expect != 2) return RDAP_E_SYNTAX;
            const int32_t t = add(T_STRING, (int32_t)i + 1, parent);
            if (t < 0) return RDAP_E_LIMIT;
            size_t j = i + 1;
            for (; j < len && s[j] != '"'; ++j) {
                const unsigned char u = (unsigned char)s[j];
                if (u < 0x20) return RDAP_E_SYNTAX;
                if (s[j] != '\\') continue;
                if (++j >= len) return RDAP_E_SYNTAX;
                if (s[j] == 'u') {
                    if (j + 4 >= len || !is_hex(s[j + 1]) || !is_hex(s[j + 2]) || !is_hex(s[j + 3]) || !is_hex(s[j + 4]))
                        return RDAP_E_SYNTAX;
                    j += 4;
                } else if (!(s[j] == '"' || s[j] == '\\' || s[j] == '/' || s[j] == 'b' || s[j] == 'f' ||
                             s[j] == 'n' || s[j] == 'r' || s[j] == 't')) {
                    return RDAP_E_SYNTAX;
                }
            }
            if (j >= len) return RDAP_E_SYNTAX;
            toks[t].end = (int32_t)j;
            i = j;
            expect = expect == 2 ? 3 : 1;
            if (parent < 0) done = 1;
            continue;
        }
        /* true, false, null, a number */
        if (expect != 0) return RDAP_E_SYNTAX;
        const int32_t t = add(T_PRIMITIVE, (int32_t)i, parent);
        if (t < 0) return RDAP_E_LIMIT;
        size_t j = i;
        while (j < len && !is_space(s[j]) && s[j] != ',' && s[j] != '}' && s[j] != ']' && s[j] != ':') {
            const char p = s[j];
            if (!((p >= '0' && p <= '9') || p == '-' || p == '+' || p == '.' || p == 'e' || p == 'E' ||
                  (p >= 'a' && p <= 'z')))
                return RDAP_E_SYNTAX;
            ++j;
        }
        toks[t].end = (int32_t)j;
        {
            const size_t n = j - i;
            const char *p = s + i;
            const int word = (n == 4 && p[0] == 't' && p[1] == 'r' && p[2] == 'u' && p[3] == 'e') ||
                             (n == 5 && p[0] == 'f' && p[1] == 'a' && p[2] == 'l' && p[3] == 's' && p[4] == 'e') ||
                             (n == 4 && p[0] == 'n' && p[1] == 'u' && p[2] == 'l' && p[3] == 'l');
            if (!word && !((p[0] >= '0' && p[0] <= '9') || p[0] == '-')) return RDAP_E_SYNTAX;
        }
        i = j - 1;
        expect = 1;
        if (parent < 0) done = 1;
    }
    return done && depth == 0 ? RDAP_OK : RDAP_E_SYNTAX;
}

/* -------------------------------------------------------------- navigation */

static const char *src;

/* The token after t's whole value */
static int32_t skip(int32_t t) {
    int32_t j = t + 1;
    while (j < ntoks && toks[j].start < toks[t].end) ++j;
    return j;
}

static int key_is(int32_t t, const char *key) {
    if (toks[t].type != T_STRING) return 0;
    int32_t i = toks[t].start;
    for (; *key; ++key, ++i)
        if (i >= toks[t].end || src[i] != *key) return 0;
    return i == toks[t].end;
}

/* The value of `key` in object o, or -1 */
static int32_t member(int32_t o, const char *key) {
    if (o < 0 || toks[o].type != T_OBJECT) return -1;
    for (int32_t k = o + 1; k < ntoks && toks[k].start < toks[o].end; k = skip(k + 1)) {
        if (k + 1 >= ntoks) return -1;
        if (key_is(k, key)) return k + 1;
    }
    return -1;
}

/* Array elements: first, then next */
static int32_t first(int32_t a) {
    if (a < 0 || toks[a].type != T_ARRAY) return -1;
    return a + 1 < ntoks && toks[a + 1].start < toks[a].end ? a + 1 : -1;
}
static int32_t next(int32_t a, int32_t e) {
    const int32_t n = skip(e);
    return n < ntoks && toks[n].start < toks[a].end ? n : -1;
}

static void put_utf8(char *out, size_t size, size_t *n, uint32_t cp) {
    char b[4];
    size_t k;
    if (cp < 0x80) { b[0] = (char)cp; k = 1; }
    else if (cp < 0x800) { b[0] = (char)(0xC0 | (cp >> 6)); b[1] = (char)(0x80 | (cp & 63)); k = 2; }
    else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | (cp >> 12)); b[1] = (char)(0x80 | ((cp >> 6) & 63)); b[2] = (char)(0x80 | (cp & 63)); k = 3;
    } else {
        b[0] = (char)(0xF0 | (cp >> 18)); b[1] = (char)(0x80 | ((cp >> 12) & 63));
        b[2] = (char)(0x80 | ((cp >> 6) & 63)); b[3] = (char)(0x80 | (cp & 63)); k = 4;
    }
    if (*n + k >= size) return;
    for (size_t i = 0; i < k; ++i) out[(*n)++] = b[i];
}

static uint32_t hex4(const char *p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
        const char c = p[i];
        v = v * 16 + (uint32_t)(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    return v;
}

/* A string token, unescaped, control characters as spaces; "" for others.
   A value that does not fit is cut, with '+' at the end. */
static void text(int32_t t, char *out, size_t size) {
    size_t n = 0;
    if (!size) return;
    out[0] = 0;
    if (t < 0 || toks[t].type != T_STRING) return;
    for (int32_t i = toks[t].start; i < toks[t].end; ++i) {
        uint32_t cp = (unsigned char)src[i];
        if (cp == '\\') {
            const char e = src[++i];
            switch (e) {
            case 'b': case 'f': case 'n': case 'r': case 't': cp = ' '; break;
            case 'u':
                cp = hex4(src + i + 1);
                i += 4;
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < toks[t].end && src[i + 1] == '\\' && src[i + 2] == 'u') {
                    const uint32_t lo = hex4(src + i + 3);
                    if (lo >= 0xDC00 && lo < 0xE000) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i += 6;
                    }
                }
                if (cp >= 0xD800 && cp < 0xE000) cp = '?';     /* a lone surrogate */
                break;
            default: cp = (unsigned char)e; break;
            }
            if (cp < 0x20 || cp == 0x7f) cp = ' ';
            if (n + 2 >= size) { out[size - 2] = '+'; out[size - 1] = 0; return; }
            put_utf8(out, size - 1, &n, cp);
            continue;
        }
        if (cp < 0x20 || cp == 0x7f) cp = ' ';
        if (n + 2 >= size) { out[size - 2] = '+'; out[size - 1] = 0; return; }
        out[n++] = (char)cp;
    }
    out[n] = 0;
}

static void append(char *out, size_t size, const char *sep, const char *value) {
    size_t n = 0;
    if (!value[0]) return;
    while (out[n]) ++n;
    if (n && sep) for (; *sep && n + 1 < size; ++sep) out[n++] = *sep;
    for (; *value && n + 1 < size; ++value) out[n++] = *value;
    if (*value && n >= 1) out[n - 1] = '+';
    out[n] = 0;
}

static int text_is(int32_t t, const char *value) { return t >= 0 && key_is(t, value); }

/* ----------------------------------------------------------------- members */

/* A vCard (RFC 7095) property's text: ["fn", {}, "text", "Example Inc."] */
static void vcard(int32_t entity, const char *property, char *out, size_t size) {
    out[0] = 0;
    const int32_t card = member(entity, "vcardArray");
    const int32_t version = first(card);
    const int32_t props = version >= 0 ? next(card, version) : -1;
    for (int32_t p = first(props); p >= 0; p = next(props, p)) {
        const int32_t name = first(p);
        if (!text_is(name, property)) continue;
        const int32_t params = next(p, name);
        const int32_t type = params >= 0 ? next(p, params) : -1;
        const int32_t value = type >= 0 ? next(p, type) : -1;
        text(value, out, size);
        if (out[0]) return;
    }
}

static int has_role(int32_t entity, const char *role) {
    const int32_t roles = member(entity, "roles");
    for (int32_t r = first(roles); r >= 0; r = next(roles, r))
        if (text_is(r, role)) return 1;
    return 0;
}

static void entities(int32_t object, rdap_result *out, int depth) {
    const int32_t list = member(object, "entities");
    if (depth > 3) return;
    for (int32_t e = first(list); e >= 0; e = next(list, e)) {
        char value[RDAP_FIELD];
        if (has_role(e, "registrant") && !out->holder[0]) {
            vcard(e, "fn", value, sizeof value);
            if (!value[0]) vcard(e, "org", value, sizeof value);
            if (value[0]) append(out->holder, sizeof out->holder, 0, value);
        }
        if (has_role(e, "registrar") && !out->registrar[0]) {
            vcard(e, "fn", value, sizeof value);
            append(out->registrar, sizeof out->registrar, 0, value);
        }
        if (has_role(e, "abuse") && !out->abuse[0]) {
            vcard(e, "email", value, sizeof value);
            if (!value[0]) vcard(e, "fn", value, sizeof value);
            append(out->abuse, sizeof out->abuse, 0, value);
        }
        entities(e, out, depth + 1);
    }
}

static void date(int32_t t, char *out, size_t size) {
    char full[40];
    text(t, full, sizeof full);
    /* 2026-01-02T03:04:05Z: the date is enough */
    size_t n = 0;
    while (full[n] && full[n] != 'T' && n + 1 < size) { out[n] = full[n]; ++n; }
    out[n] = 0;
}

int rdap_parse(const char *json, size_t len, rdap_result *out) {
    for (size_t i = 0; i < sizeof *out; ++i) ((char *)out)[i] = 0;
    src = json;
    const int e = tokenize(json, len);
    if (e) return e;
    if (!ntoks || toks[0].type != T_OBJECT) return RDAP_E_SHAPE;
    const int32_t error = member(0, "errorCode");
    if (error >= 0 && toks[error].type == T_PRIMITIVE && toks[error].end - toks[error].start == 3 &&
        json[toks[error].start] == '4' && json[toks[error].start + 1] == '0' && json[toks[error].start + 2] == '4') {
        out->not_found = 1;
        return RDAP_OK;
    }
    text(member(0, "objectClassName"), out->kind, sizeof out->kind);
    if (!out->kind[0]) return RDAP_E_SHAPE;
    const int domain = text_is(member(0, "objectClassName"), "domain");
    text(member(0, "handle"), out->handle, sizeof out->handle);
    text(member(0, domain ? "ldhName" : "name"), out->name, sizeof out->name);
    for (char *c = out->name; domain && *c; ++c)
        if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
    /* The range: the CIDR when given (cidr0 extension), else start - end */
    const int32_t cidrs = member(0, "cidr0_cidrs");
    for (int32_t c = first(cidrs); c >= 0; c = next(cidrs, c)) {
        char prefix[24], length[8];
        text(member(c, "v4prefix"), prefix, sizeof prefix);
        const int32_t l = member(c, "length");
        length[0] = 0;
        if (l >= 0 && toks[l].type == T_PRIMITIVE && toks[l].end - toks[l].start < 4) {
            int32_t k = 0;
            length[k++] = '/';
            for (int32_t i = toks[l].start; i < toks[l].end; ++i) length[k++] = json[i];
            length[k] = 0;
        }
        if (prefix[0] && length[0]) {
            append(prefix, sizeof prefix, 0, length);
            append(out->range, sizeof out->range, ", ", prefix);
        }
    }
    if (!out->range[0]) {
        char start[48], end[48];
        text(member(0, "startAddress"), start, sizeof start);
        text(member(0, "endAddress"), end, sizeof end);
        if (start[0] && end[0]) {
            append(out->range, sizeof out->range, 0, start);
            append(out->range, sizeof out->range, " - ", end);
        }
    }
    text(member(0, "country"), out->country, sizeof out->country);
    text(member(0, "type"), out->type, sizeof out->type);
    const int32_t status = member(0, "status");
    for (int32_t s = first(status); s >= 0; s = next(status, s)) {
        char one[RDAP_FIELD];
        text(s, one, sizeof one);
        append(out->status, sizeof out->status, ", ", one);
    }
    const int32_t events = member(0, "events");
    for (int32_t v = first(events); v >= 0; v = next(events, v)) {
        const int32_t action = member(v, "eventAction"), when = member(v, "eventDate");
        if (text_is(action, "registration")) date(when, out->created, sizeof out->created);
        else if (text_is(action, "last changed")) date(when, out->updated, sizeof out->updated);
        else if (text_is(action, "expiration")) date(when, out->expires, sizeof out->expires);
    }
    entities(0, out, 0);
    const int32_t servers = member(0, "nameservers");
    for (int32_t s = first(servers); s >= 0; s = next(servers, s)) {
        char one[RDAP_FIELD];
        text(member(s, "ldhName"), one, sizeof one);
        for (char *c = one; *c; ++c)
            if (*c >= 'A' && *c <= 'Z') *c = (char)(*c - 'A' + 'a');
        append(out->nameservers, sizeof out->nameservers, ", ", one);
    }
    return RDAP_OK;
}

/* -------------------------------------------------------------------- HTTP */

static int lower_is(const char *p, const char *end, const char *word) {
    for (; *word; ++p, ++word) {
        if (p >= end) return 0;
        const char c = (*p >= 'A' && *p <= 'Z') ? (char)(*p - 'A' + 'a') : *p;
        if (c != *word) return 0;
    }
    return 1;
}

static const char *find_crlf(const char *p, const char *end) {
    for (; p + 1 < end; ++p)
        if (p[0] == '\r' && p[1] == '\n') return p;
    return 0;
}

int rdap_http_response(char *bytes, size_t len, unsigned *status, char **body, size_t *body_len,
                       char *location, size_t location_size) {
    const char *end = bytes + len;
    *status = 0;
    *body = 0;
    *body_len = 0;
    if (location_size) location[0] = 0;
    if (len < 12 || !lower_is(bytes, end, "http/1.") || bytes[8] != ' ') return -1;
    for (int i = 9; i < 12; ++i) {
        if (bytes[i] < '0' || bytes[i] > '9') return -1;
        *status = *status * 10 + (unsigned)(bytes[i] - '0');
    }
    const char *line = find_crlf(bytes, end);
    if (!line) return -1;
    line += 2;
    int chunked = 0;
    int have_length = 0;
    size_t length = 0;
    for (;;) {
        const char *eol = find_crlf(line, end);
        if (!eol) return -1;
        if (eol == line) { line += 2; break; }            /* the blank line */
        const char *colon = line;
        while (colon < eol && *colon != ':') ++colon;
        if (colon == eol) return -1;
        const char *value = colon + 1;
        while (value < eol && (*value == ' ' || *value == '\t')) ++value;
        if (lower_is(line, colon, "content-length") && colon - line == 14) {
            if (value == eol) return -1;
            length = 0;
            for (const char *v = value; v < eol; ++v) {
                if (*v < '0' || *v > '9' || length > 100000000u) return -1;
                length = length * 10 + (size_t)(*v - '0');
            }
            have_length = 1;
        } else if (lower_is(line, colon, "transfer-encoding") && colon - line == 17) {
            chunked = lower_is(value, eol, "chunked");
            if (!chunked) return -1;                     /* nothing else is acceptable here */
        } else if (lower_is(line, colon, "location") && colon - line == 8 && location_size) {
            size_t n = 0;
            for (const char *v = value; v < eol && n + 1 < location_size; ++v)
                location[n++] = (*v < 0x20 || *v == 0x7f) ? '?' : *v;
            location[n] = 0;
        }
        line = eol + 2;
    }
    char *b = (char *)line;
    if (chunked) {
        /* Decoded in place: the data never moves forward */
        char *in = b, *outp = b;
        for (;;) {
            size_t size = 0;
            const char *eol = find_crlf(in, end);
            if (!eol || eol == in) return -1;
            const char *p = in;
            for (; p < eol && *p != ';'; ++p) {
                if (!is_hex(*p) || size > 0x1000000u) return -1;
                size = size * 16 + (size_t)(*p <= '9' ? *p - '0' : (*p | 0x20) - 'a' + 10);
            }
            in = (char *)eol + 2;
            if (!size) break;                            /* trailers are ignored */
            if ((size_t)(end - in) < size + 2 || in[size] != '\r' || in[size + 1] != '\n') return -1;
            for (size_t i = 0; i < size; ++i) outp[i] = in[i];
            outp += size;
            in += size + 2;
        }
        *body = b;
        *body_len = (size_t)(outp - b);
        return 0;
    }
    if (have_length) {
        if ((size_t)(end - b) < length) return -1;       /* cut short */
        *body = b;
        *body_len = length;
        return 0;
    }
    *body = b;
    *body_len = (size_t)(end - b);
    return 0;
}

size_t rdap_http_request(char *out, size_t size, const char *host, const char *path) {
    out[0] = 0;
    const char *parts[] = {"GET ", path, " HTTP/1.1\r\nHost: ", host,
                           "\r\nAccept: application/rdap+json\r\nUser-Agent: KOs-ipinfo/1\r\nConnection: close\r\n\r\n"};
    size_t n = 0;
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; ++i)
        for (const char *p = parts[i]; *p; ++p) {
            if (n + 1 >= size) { out[0] = 0; return 0; }
            out[n++] = *p;
        }
    out[n] = 0;
    return n;
}

uint64_t rdap_unix_seconds(unsigned year, unsigned month, unsigned day, unsigned hour, unsigned minute,
                           unsigned second) {
    if (year < 1970 || year > 2099 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 ||
        minute > 59 || second > 60)
        return 0;
    /* days from civil (H. Hinnant), for years after 1970 */
    const unsigned y = year - (month <= 2);
    const unsigned era = y / 400, yoe = y - era * 400;
    const unsigned doy = (153 * (month + (month > 2 ? (unsigned)-3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const uint64_t days = (uint64_t)era * 146097 + doe - 719468;
    return days * 86400 + hour * 3600u + minute * 60u + second;
}
