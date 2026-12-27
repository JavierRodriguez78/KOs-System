#include "web_page_css.h"

static unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32u : c; }
static int space(unsigned c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

/* s[i..] starts with the ASCII text z, case folded */
static int at(const char *s, uint32_t n, uint32_t i, const char *z) {
    for (; *z; ++z, ++i)
        if (i >= n || lower((unsigned char)s[i]) != (unsigned char)*z) return 0;
    return 1;
}
/* "<name" followed by the end of the tag name */
static int tag(const char *s, uint32_t n, uint32_t i, const char *name) {
    if (!at(s, n, i, "<") || !at(s, n, i + 1, name)) return 0;
    uint32_t j = i + 1;
    while (name[j - i - 1]) ++j;
    return j == n || space((unsigned char)s[j]) || s[j] == '>' || s[j] == '/';
}
static uint32_t find(const char *s, uint32_t n, uint32_t i, const char *z) {
    while (i < n && !at(s, n, i, z)) ++i;
    return i;
}
/* The end of the start tag that begins at i, quotes respected; n if none */
static uint32_t tag_end(const char *s, uint32_t n, uint32_t i) {
    char quote = 0;
    for (; i < n; ++i) {
        if (quote) { if (s[i] == quote) quote = 0; }
        else if (s[i] == '"' || s[i] == '\'') quote = s[i];
        else if (s[i] == '>') return i;
    }
    return n;
}
/* A media attribute that names neither screen nor all (print, speech…) */
static int other_media(const char *s, uint32_t from, uint32_t to) {
    const uint32_t m = find(s, to, from, "media");
    if (m == to) return 0;
    uint32_t i = m + 5;
    while (i < to && space((unsigned char)s[i])) ++i;
    if (i == to || s[i] != '=') return 0;
    return find(s, to, i, "screen") == to && find(s, to, i, "all") == to;
}

struct Sheet { char *out; uint32_t used, capacity; unsigned blocks, rules; int full; };

/* Append css up to its last whole rule that fits */
static void append(struct Sheet *sh, const char *css, uint32_t n) {
    uint32_t keep = 0;
    unsigned depth = 0, blocks = sh->blocks;
    char quote = 0;
    for (uint32_t i = 0; i < n && !sh->full; ++i) {
        const char c = css[i];
        if (quote) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
        } else if (c == '/' && i + 1 < n && css[i + 1] == '*') {
            const uint32_t end = find(css, n, i + 2, "*/");
            if (end == n) break;
            i = end + 1;
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == '{') ++depth;
        else if (c == '}' && depth && !--depth) {
            if (sh->used + i + 1 > sh->capacity || blocks + 1 > sh->rules) { sh->full = 1; break; }
            ++blocks;
            keep = i + 1;
        }
    }
    for (uint32_t i = 0; i < keep; ++i) sh->out[sh->used + i] = css[i];
    sh->used += keep;
    sh->blocks = blocks;
    /* A separator, so that two sheets never run together */
    if (keep && sh->used < sh->capacity) sh->out[sh->used++] = '\n';
}

uint32_t web_page_css(const char *html, uint32_t length, const char *base, uint32_t base_length,
                      unsigned rules, char *out, uint32_t capacity) {
    struct Sheet sh = {out, 0, capacity, 0, rules, 0};
    if (!out || (!base && base_length) || (!html && length)) return 0;
    append(&sh, base, base_length);
    for (uint32_t i = 0; i < length && !sh.full; ++i) {
        if (html[i] != '<') continue;
        if (at(html, length, i, "<!--")) {
            i = find(html, length, i + 4, "-->");
            if (i < length) i += 2;
        } else if (tag(html, length, i, "script")) {
            i = find(html, length, tag_end(html, length, i), "</script");
        } else if (tag(html, length, i, "style")) {
            const uint32_t gt = tag_end(html, length, i);
            if (gt == length) break;
            const uint32_t end = find(html, length, gt + 1, "</style");
            if (!other_media(html, i, gt)) append(&sh, html + gt + 1, end - gt - 1);
            i = end;
        }
    }
    return sh.used;
}
