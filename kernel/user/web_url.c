#include "web_url.h"

static int digit(char c) { return c >= '0' && c <= '9'; }
static char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 'a' - 'A') : c; }
static int alpha(char c) { return lower(c) >= 'a' && lower(c) <= 'z'; }
static int hex(char c) {
    if (digit(c)) return c - '0';
    c = lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static int unreserved(char c) {
    return alpha(c) || digit(c) || c == '-' || c == '.' || c == '_' || c == '~';
}

static int pchar(char c) {
    switch (c) {
    case '!': case '$': case '&': case '\'': case '(': case ')': case '*':
    case '+': case ',': case ';': case '=': case ':': case '@': return 1;
    default: return unreserved(c);
    }
}

static size_t size(const char *s) {
    size_t n = 0;
    while (s[n]) ++n;
    return n;
}

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int scheme_is(const char *s, size_t n, const char *name) {
    for (size_t i = 0; i < n; ++i)
        if (!name[i] || lower(s[i]) != name[i]) return 0;
    return !name[n];
}

static int numeric_label(const char *s, size_t n) {
    size_t i = 0;
    if (n >= 2 && s[0] == '0' && lower(s[1]) == 'x') {
        i = 2;
        while (i < n && hex(s[i]) >= 0) ++i;
    } else {
        while (i < n && digit(s[i])) ++i;
    }
    return i == n;
}

static int ipv4(const char *s, size_t n) {
    size_t i = 0;
    for (unsigned part = 0; part < 4; ++part) {
        size_t start = i;
        unsigned v = 0;
        while (i < n && digit(s[i])) {
            if (i - start == 3) return 0;
            v = v * 10u + (unsigned)(s[i++] - '0');
        }
        if (start == i || v > 255 || (i - start > 1 && s[start] == '0')) return 0;
        if (part != 3 && (i == n || s[i++] != '.')) return 0;
    }
    return i == n;
}

static enum web_url_result authority(struct web_url *u, const char *s, size_t n) {
    size_t host_end = 0, start = 0;
    while (host_end < n && s[host_end] != ':') ++host_end;
    size_t h = host_end;
    if (h && s[h - 1] == '.') --h;
    if (!h || s[h - 1] == '.') return WEB_URL_INVALID;
    if (h >= WEB_URL_HOST_CAP) return WEB_URL_TOO_LONG;
    for (size_t i = 0; i <= h; ++i) {
        if (i == h || s[i] == '.') {
            size_t len = i - start;
            if (!len || len > 63 || s[start] == '-' || s[i - 1] == '-') return WEB_URL_INVALID;
            if (len >= 4 && lower(s[start]) == 'x' && lower(s[start + 1]) == 'n' &&
                s[start + 2] == '-' && s[start + 3] == '-') return WEB_URL_UNSUPPORTED;
            if (i == h && numeric_label(s + start, len) && !ipv4(s, h)) return WEB_URL_INVALID;
            start = i + 1;
        } else if (!alpha(s[i]) && !digit(s[i]) && s[i] != '-') {
            return WEB_URL_INVALID;
        }
    }
    for (size_t i = 0; i < h; ++i) u->host[i] = lower(s[i]);
    u->host[h] = 0;
    unsigned p = u->scheme == WEB_URL_HTTPS ? 443u : 80u;
    if (host_end < n) {
        size_t i = host_end + 1;
        if (i == n || n - i > 5) return WEB_URL_INVALID;
        p = 0;
        for (; i < n; ++i) {
            if (!digit(s[i])) return WEB_URL_INVALID;
            p = p * 10u + (unsigned)(s[i] - '0');
        }
        if (!p || p > 65535u) return WEB_URL_INVALID;
    }
    u->port = (unsigned short)p;
    return WEB_URL_OK;
}

/* Copy components with percent escapes preserved and normalized, not
 * decoded. Reject encoded path structure and raw ASCII controls. */
static enum web_url_result component(char *dst, size_t cap, const char *s, size_t n,
                                     int path, int internal) {
    static const char digits[] = "0123456789ABCDEF";
    if (n >= cap) return WEB_URL_TOO_LONG;
    for (size_t i = 0; i < n; ++i) {
        char c = s[i];
        if (c == '%' && !internal) {
            if (n - i < 3) return WEB_URL_INVALID;
            int a = hex(s[i + 1]), b = hex(s[i + 2]);
            if (a < 0 || b < 0) return WEB_URL_INVALID;
            int v = a * 16 + b;
            if (v < 32 || v == 127 || (path && (v == '/' || v == '\\' ||
                v == '.' || v == '%' || v == '?' || v == '#'))) return WEB_URL_INVALID;
            dst[i] = '%'; dst[i + 1] = digits[a]; dst[i + 2] = digits[b];
            i += 2;
        } else if ((internal ? unreserved(c) : pchar(c)) ||
                   (!path && (c == '/' || c == '?'))) {
            dst[i] = c;
        } else {
            return WEB_URL_INVALID;
        }
    }
    dst[n] = 0;
    return WEB_URL_OK;
}

static enum web_url_result path_append(char *dst, size_t used, const char *s, size_t n,
                                       int internal) {
    size_t i = 0;
    for (;;) {
        size_t seg = i;
        while (i < n && s[i] != '/') ++i;
        size_t len = i - seg;
        if (!len && i < n) return WEB_URL_INVALID;
        if (len == 1 && s[seg] == '.') {
            /* The existing trailing slash already represents this segment. */
        } else if (len == 2 && s[seg] == '.' && s[seg + 1] == '.') {
            if (used > 1) {
                --used;
                while (used > 1 && dst[used - 1] != '/') --used;
            } else if (internal) return WEB_URL_BLOCKED;
        } else {
            enum web_url_result r = component(dst + used, WEB_URL_PATH_CAP - used,
                                               s + seg, len, 1, internal);
            if (r != WEB_URL_OK) return r;
            used += len;
            if (i < n) {
                if (used + 1 >= WEB_URL_PATH_CAP) return WEB_URL_TOO_LONG;
                dst[used++] = '/';
            }
        }
        if (i == n) break;
        ++i;
    }
    dst[used] = 0;
    return WEB_URL_OK;
}

enum web_url_result web_url_parse(const char *s, size_t n, const struct web_url *base,
                                  struct web_url *out) {
    struct web_url u = {0};
    size_t pos = 0, mark = 0, end = 0;
    int absolute = 0, has_authority = 0;
    enum web_url_result r;
    if (!s || !out) return WEB_URL_INVALID;
    if (n > WEB_URL_INPUT_MAX) return WEB_URL_TOO_LONG;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c >= 128) return WEB_URL_UNSUPPORTED;
        if (c <= 32 || c == 127 || c == '\\') return WEB_URL_INVALID;
    }
    while (mark < n && s[mark] != '/' && s[mark] != '?' && s[mark] != '#' && s[mark] != ':') ++mark;
    if (mark < n && s[mark] == ':') {
        absolute = 1;
        if (scheme_is(s, mark, "https")) u.scheme = WEB_URL_HTTPS;
        else if (scheme_is(s, mark, "http")) u.scheme = WEB_URL_HTTP;
        else if (scheme_is(s, mark, "kos")) u.scheme = WEB_URL_KOS;
        else return WEB_URL_UNSUPPORTED;
        pos = mark + 1;
    } else {
        if (!base) return WEB_URL_INVALID;
        u = *base;
    }
    u.has_fragment = 0;
    u.fragment[0] = 0;
    if (n - pos >= 2 && s[pos] == '/' && s[pos + 1] == '/') {
        if (u.scheme == WEB_URL_KOS) return WEB_URL_BLOCKED;
        has_authority = 1;
        pos += 2;
        end = pos;
        while (end < n && s[end] != '/' && s[end] != '?' && s[end] != '#') ++end;
        r = authority(&u, s + pos, end - pos);
        if (r != WEB_URL_OK) return r;
        pos = end;
    }
    if (absolute && ((u.scheme != WEB_URL_KOS && !has_authority) ||
                     (u.scheme == WEB_URL_KOS && (pos == n || s[pos] != '/'))))
        return WEB_URL_INVALID;
    end = pos;
    while (end < n && s[end] != '?' && s[end] != '#') ++end;
    if (end != pos || absolute || has_authority) {
        size_t used = 1;
        if (end != pos && s[pos] == '/') ++pos;
        else if (!absolute && !has_authority) {
            used = size(u.path);
            while (used > 1 && u.path[used - 1] != '/') --used;
        }
        u.path[0] = '/';
        r = path_append(u.path, used, s + pos, end - pos, u.scheme == WEB_URL_KOS);
        if (r != WEB_URL_OK) return r;
        u.has_query = 0;
        u.query[0] = 0;
    }
    pos = end;
    if (pos < n && s[pos] == '?') {
        if (u.scheme == WEB_URL_KOS) return WEB_URL_BLOCKED;
        end = ++pos;
        while (end < n && s[end] != '#') ++end;
        r = component(u.query, sizeof(u.query), s + pos, end - pos, 0, 0);
        if (r != WEB_URL_OK) return r;
        u.has_query = 1;
        pos = end;
    }
    if (pos < n) {
        ++pos;
        r = component(u.fragment, sizeof(u.fragment), s + pos, n - pos, 0,
                      u.scheme == WEB_URL_KOS);
        if (r != WEB_URL_OK) return r;
        u.has_fragment = 1;
    }
    *out = u;
    return WEB_URL_OK;
}

int web_url_same_origin(const struct web_url *a, const struct web_url *b) {
    return a && b && a->scheme != WEB_URL_KOS && a->scheme == b->scheme &&
           a->port == b->port && equal(a->host, b->host);
}

enum web_url_result web_url_check(enum web_url_use use, const struct web_url *document,
                                  const struct web_url *previous, const struct web_url *target,
                                  unsigned followed) {
    if (!target) return WEB_URL_INVALID;
    switch (use) {
    case WEB_URL_USER_NAVIGATION:
        return !document && !previous ? WEB_URL_OK : WEB_URL_INVALID;
    case WEB_URL_LINK:
    case WEB_URL_RESOURCE:
        if (!document || previous) return WEB_URL_INVALID;
        break;
    case WEB_URL_NAV_REDIRECT:
    case WEB_URL_RESOURCE_REDIRECT:
        if (!document || !previous) return WEB_URL_INVALID;
        if (followed >= WEB_URL_MAX_REDIRECTS) return WEB_URL_REDIRECT_LIMIT;
        if (previous->scheme == WEB_URL_KOS || target->scheme == WEB_URL_KOS ||
            (previous->scheme == WEB_URL_HTTPS && target->scheme == WEB_URL_HTTP))
            return WEB_URL_BLOCKED;
        if (use == WEB_URL_RESOURCE_REDIRECT && !web_url_same_origin(document, previous))
            return WEB_URL_BLOCKED;
        break;
    default:
        return WEB_URL_INVALID;
    }
    if ((document->scheme == WEB_URL_KOS) != (target->scheme == WEB_URL_KOS) ||
        (document->scheme == WEB_URL_HTTPS && target->scheme == WEB_URL_HTTP))
        return WEB_URL_BLOCKED;
    if (use == WEB_URL_RESOURCE || use == WEB_URL_RESOURCE_REDIRECT)
        return web_url_same_origin(document, target) ? WEB_URL_OK : WEB_URL_BLOCKED;
    return WEB_URL_OK;
}
