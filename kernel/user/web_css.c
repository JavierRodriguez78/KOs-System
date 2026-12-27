#include "web_css.h"

enum { DESC_MAX = 4, CLASS_MAX = 3, IDENT_MAX = 48 };
#define INHERIT 0xffffffffu
#define INITIAL 0xfffffffeu
#define UNSET 0xfffffffdu
#define CURRENT 0xfffffffcu

const char web_css_browser_defaults[] =
    "h1{font-size:24px;font-weight:bold} h2{font-size:20px;font-weight:bold}"
    "a{color:blue} pre{font-family:monospace} code{font-family:monospace}"
    /* Form controls (#167): dark text on a light field, as other browsers draw them */
    "input{color:#111111;background-color:#ffffff;border-width:1px;border-color:#767676;padding:2px}"
    "button{color:#111111;background-color:#e1e5ec;border-width:1px;border-color:#767676;padding:2px}";
const uint32_t web_css_browser_defaults_length = sizeof(web_css_browser_defaults) - 1u;

struct Span { const char *p; uint32_t n; };
struct Compound { struct Span type, id, classes[CLASS_MAX]; unsigned count; };
struct Selector { struct Compound steps[DESC_MAX]; unsigned count, specificity; };
struct Context { const struct web_dom *dom; struct web_css *css; unsigned rules, decls; };

static const char *const props[CSS_PROP_COUNT] = {
    "color", "background-color", "font-size", "font-weight", "font-family",
    "margin", "padding", "border-width", "border-color", "display"
};
static const uint32_t defaults[CSS_PROP_COUNT] = {
    0, WEB_CSS_TRANSPARENT, 16, 400, CSS_SANS, 0, 0, 0, CURRENT, 0
};

static unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32u : c; }
static int alpha(unsigned c) { c = lower(c); return c >= 'a' && c <= 'z'; }
static int digit(unsigned c) { return c >= '0' && c <= '9'; }
static int ws(unsigned c) { return c == 32 || c == 9 || c == 10 || c == 12 || c == 13; }
static int ident_start(unsigned c) { return alpha(c) || c == '-' || c == '_'; }
static int ident_more(unsigned c) { return ident_start(c) || digit(c); }

static int equal(struct Span s, const char *z, int fold) {
    for (uint32_t i = 0; i < s.n; ++i)
        if (!z[i] || (fold ? lower((unsigned char)s.p[i]) : (unsigned char)s.p[i])
                     != (unsigned char)z[i]) return 0;
    return !z[s.n];
}
static struct Span trim(struct Span s) {
    while (s.n && ws((unsigned char)*s.p)) { ++s.p; --s.n; }
    while (s.n && ws((unsigned char)s.p[s.n - 1])) --s.n;
    return s;
}
static struct Span read_ident(struct Span s, uint32_t *p) {
    uint32_t first = *p;
    if (first < s.n && ident_start((unsigned char)s.p[first])) {
        ++*p;
        while (*p < s.n && ident_more((unsigned char)s.p[*p])) ++*p;
    }
    const uint32_t n = *p - first;
    return (struct Span){s.p + first, n <= IDENT_MAX ? n : 0};
}
static int selector(struct Span s, struct Selector *sel) {
    uint32_t p = 0;
    s = trim(s);
    *sel = (struct Selector){0};
    while (p < s.n) {
        if (sel->count == DESC_MAX) return 0;
        struct Compound *c = &sel->steps[sel->count++];
        if (s.p[p] == '*') ++p;
        else if (ident_start((unsigned char)s.p[p])) {
            c->type = read_ident(s, &p);
            if (!c->type.n) return 0;
            ++sel->specificity;
        } else if (s.p[p] != '.' && s.p[p] != '#') return 0;
        while (p < s.n && (s.p[p] == '.' || s.p[p] == '#')) {
            char marker = s.p[p++];
            struct Span name = read_ident(s, &p);
            if (!name.n) return 0;
            if (marker == '#') {
                if (c->id.n) return 0;
                c->id = name;
                sel->specificity += 0x10000u;
            } else {
                if (c->count == CLASS_MAX) return 0;
                c->classes[c->count++] = name;
                sel->specificity += 0x100u;
            }
        }
        if (p < s.n && !ws((unsigned char)s.p[p])) return 0;
        while (p < s.n && ws((unsigned char)s.p[p])) ++p;
    }
    return sel->count != 0;
}

static int has_class(const char *z, struct Span name) {
    while (*z) {
        while (*z && ws((unsigned char)*z)) ++z;
        const char *word = z;
        while (*z && !ws((unsigned char)*z)) ++z;
        uint32_t n = (uint32_t)(z - word);
        if (n != name.n) continue;
        uint32_t i = 0;
        while (i < n && word[i] == name.p[i]) ++i;
        if (i == n) return 1;
    }
    return 0;
}
static int match(const struct web_dom *d, uint16_t idx, const struct Compound *c) {
    const struct web_dom_node *n = &d->nodes[idx];
    const char *name = web_dom_tag_name(n->kind);
    if (!name || (c->type.n && !equal(c->type, name, 1))) return 0;
    if (c->id.n && (!n->id || !equal(c->id, d->strings + n->id, 0))) return 0;
    for (unsigned k = 0; k < c->count; ++k)
        if (!n->classes || !has_class(d->strings + n->classes, c->classes[k])) return 0;
    return 1;
}
static int matches(const struct web_dom *d, uint16_t idx, const struct Selector *sel) {
    unsigned i = sel->count - 1;
    if (!match(d, idx, &sel->steps[i])) return 0;
    while (i) {
        --i;
        do { idx = d->nodes[idx].parent; } while (idx && !match(d, idx, &sel->steps[i]));
        if (!idx) return 0;
    }
    return 1;
}

static int hex(unsigned c) {
    c = lower(c);
    return digit(c) ? (int)(c - '0') : c >= 'a' && c <= 'f' ? (int)(c - 'a' + 10u) : -1;
}
static int color(struct Span s, uint32_t *value) {
    static const char *const name[] = {
        "black", "white", "red", "green", "blue", "yellow", "gray", "grey", "navy"
    };
    static const uint32_t rgb[] = {0, 0xffffff, 0xff0000, 0x008000, 0x0000ff,
                                  0xffff00, 0x808080, 0x808080, 0x000080};
    if ((s.n == 4 || s.n == 7) && s.p[0] == '#') {
        uint32_t v = 0;
        for (uint32_t i = 1; i < s.n; ++i) {
            int k = hex((unsigned char)s.p[i]);
            if (k < 0) return 0;
            v = s.n == 4 ? (v << 8) | (uint32_t)(k * 17) : (v << 4) | (uint32_t)k;
        }
        *value = v;
        return 1;
    }
    for (unsigned i = 0; i < sizeof(rgb) / sizeof(*rgb); ++i)
        if (equal(s, name[i], 1)) { *value = rgb[i]; return 1; }
    return 0;
}
static int pixels(struct Span s, unsigned p, uint32_t *value) {
    uint32_t i = 0, n = 0;
    while (i < s.n && digit((unsigned char)s.p[i])) {
        n = n * 10u + (uint32_t)(s.p[i++] - '0');
        if (n > 512) return 0;
    }
    if (!i || (!n && p == CSS_FONT_SIZE) ||
        (i == s.n ? n != 0 : !equal((struct Span){s.p + i, s.n - i}, "px", 1))) return 0;
    *value = n;
    return 1;
}
static int decode(struct Span s, unsigned p, uint32_t *v) {
    if (equal(s, "inherit", 1)) { *v = INHERIT; return 1; }
    if (equal(s, "initial", 1)) { *v = INITIAL; return 1; }
    if (equal(s, "unset", 1)) { *v = UNSET; return 1; }
    switch (p) {
    case CSS_COLOR: case CSS_BACKGROUND_COLOR: case CSS_BORDER_COLOR:
        if (equal(s, "currentcolor", 1)) { *v = p == CSS_COLOR ? INHERIT : CURRENT; return 1; }
        if (equal(s, "transparent", 1) && p != CSS_COLOR) { *v = WEB_CSS_TRANSPARENT; return 1; }
        return color(s, v);
    case CSS_FONT_FAMILY:
        if (equal(s, "serif", 1)) *v = CSS_SERIF;
        else if (equal(s, "sans-serif", 1)) *v = CSS_SANS;
        else if (equal(s, "monospace", 1)) *v = CSS_MONOSPACE;
        else return 0;
        return 1;
    case CSS_DISPLAY: {
        static const char *const shown[] = {"block", "inline", "inline-block", "list-item", "flex",
                                            "inline-flex", "grid", "inline-grid", "contents", "table"};
        if (equal(s, "none", 1)) { *v = CSS_DISPLAY_NONE; return 1; }
        for (unsigned i = 0; i < sizeof shown / sizeof *shown; ++i)
            if (equal(s, shown[i], 1)) { *v = 0; return 1; }
        return 0;
    }
    case CSS_FONT_WEIGHT:
        if (equal(s, "normal", 1)) *v = 400;
        else if (equal(s, "bold", 1)) *v = 700;
        else if (s.n == 3 && s.p[0] >= '1' && s.p[0] <= '9' && s.p[1] == '0' && s.p[2] == '0')
            *v = (uint32_t)(s.p[0] - '0') * 100;
        else return 0;
        return 1;
    default: return pixels(s, p, v);
    }
}

/* Find a separator outside quotes and ()/[]. Unknown declarations such
 * as url("a;b") are skipped as one item. Braces are handled by the caller. */
static uint32_t separator(struct Span s, uint32_t p, char a, char b) {
    char quote = 0;
    unsigned depth = 0;
    for (; p < s.n; ++p) {
        char c = s.p[p];
        if (quote) {
            if (c == '\\' && p + 1 < s.n) ++p;
            else if (c == quote) quote = 0;
        } else if (c == '\'' || c == '"') quote = c;
        else if (!depth && (c == a || c == b)) return p;
        else if (c == '(' || c == '[') ++depth;
        else if ((c == ')' || c == ']') && depth) --depth;
    }
    return s.n;
}
static unsigned priority(unsigned origin, int important) {
    /* 1 UA, 2 author, 3 inline in normal order; UA important wins. */
    return important ? (origin == 1 ? 6u : origin + 2u) : origin;
}
static int take_important(struct Span *v) {
    uint32_t at = v->n;
    while (at && alpha((unsigned char)v->p[at-1])) --at;
    if (!equal((struct Span){v->p + at, v->n - at}, "important", 1)) return 0;
    while (at && ws((unsigned char)v->p[at-1])) --at;
    if (!at || v->p[at-1] != '!') return 0;
    *v = trim((struct Span){v->p, at - 1});
    return 1;
}

static int declarations(struct Context *c, struct Span s, unsigned origin, unsigned spec,
                        const uint16_t *nodes, unsigned count) {
    for (uint32_t p = 0; p < s.n;) {
        const uint32_t end = separator(s, p, ';', ';');
        struct Span d = trim((struct Span){s.p + p, end - p});
        p = end == s.n ? end : end + 1;
        if (!d.n) continue;
        if (++c->decls > WEB_CSS_DECLS) return 0;
        const uint32_t colon = separator(d, 0, ':', ':');
        if (colon == d.n) continue;
        const struct Span name = trim((struct Span){d.p, colon});
        struct Span value = trim((struct Span){d.p + colon + 1, d.n - colon - 1});
        unsigned prop = 0;
        while (prop < CSS_PROP_COUNT && !equal(name, props[prop], 1)) ++prop;
        if (prop == CSS_PROP_COUNT) continue;
        const int important = take_important(&value);
        uint32_t v;
        if (!decode(value, prop, &v)) continue;
        const uint32_t rank = (priority(origin, important) << 24) | spec;
        for (unsigned i = 0; i < count; ++i) {
            uint16_t idx = nodes[i];
            if (c->css->ranks[idx][prop] <= rank) {
                c->css->ranks[idx][prop] = rank;
                c->css->nodes[idx].value[prop] = v;
            }
        }
    }
    return 1;
}

/* Copy the sheet into bounded scratch, ignoring comments outside strings.
 * Within this subset comments act as whitespace separators. */
static struct Span strip(char *out, const char *in, uint32_t n) {
    uint32_t j = 0;
    char quote = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const char ch = in[i];
        if (!quote && ch == '/' && i + 1 < n && in[i+1] == '*') {
            i += 2;
            while (i + 1 < n && !(in[i] == '*' && in[i+1] == '/')) ++i;
            if (i + 1 >= n) break;
            ++i;
            out[j++] = ' ';
        } else {
            out[j++] = ch;
            if (quote) {
                if (ch == '\\' && i + 1 < n) out[j++] = in[++i];
                else if (ch == quote) quote = 0;
            } else if (ch == '\'' || ch == '"') quote = ch;
        }
    }
    return (struct Span){out, j};
}
static int sheet(struct Context *c, struct web_css_input in, unsigned origin) {
    const struct Span s = strip(c->css->scratch, in.bytes, in.length);
    for (uint32_t p = 0; p < s.n;) {
        while (p < s.n && (ws((unsigned char)s.p[p]) || s.p[p] == '}' || s.p[p] == ';')) ++p;
        if (p == s.n) break;
        uint32_t x = separator(s, p, '{', ';');
        if (x == s.n) break;
        if (s.p[x] == ';') { p = x + 1; continue; }
        uint32_t y = x + 1;
        unsigned level = 1, nested = 0;
        while (level && y < s.n) {
            y = separator(s, y, '{', '}');
            if (y == s.n) break;
            if (s.p[y] == '{') { ++level; nested = 1; }
            else --level;
            ++y;
        }
        if (level) break;
        if (++c->rules > WEB_CSS_RULES) return 0;
        /* A selector list (#174): each selector it supports applies, with
           its own specificity; one it does not is skipped, not the rule */
        const struct Span list = {s.p + p, x - p};
        for (uint32_t q = 0; !nested && q <= list.n;) {
            const uint32_t comma = separator(list, q, ',', ',');
            struct Selector sel;
            if (selector((struct Span){list.p + q, comma - q}, &sel)) {
                uint16_t nodes[WEB_DOM_NODE_MAX];
                unsigned count = 0;
                for (uint16_t i = 2; i <= c->dom->count; ++i)
                    if (matches(c->dom, i, &sel)) nodes[count++] = i;
                if (!declarations(c, (struct Span){s.p + x + 1, y - x - 2},
                                  origin, sel.specificity, nodes, count)) return 0;
            }
            q = comma + 1;
        }
        p = y;
    }
    return 1;
}

static int inherited(unsigned p) {
    return p == CSS_COLOR || p == CSS_FONT_SIZE || p == CSS_FONT_FAMILY || p == CSS_FONT_WEIGHT;
}
enum web_css_result web_css_compute(const struct web_dom *dom, struct web_css_input ua,
                                    struct web_css_input author, struct web_css *out) {
    if (!out) return WEB_CSS_ARGUMENT;
    out->count = 0;
    if (!dom || !dom->count || dom->count > WEB_DOM_NODE_MAX || !dom->used ||
        dom->used > WEB_DOM_TEXT_MAX || (!ua.bytes && ua.length) || (!author.bytes && author.length))
        return WEB_CSS_ARGUMENT;
    if (ua.length > WEB_CSS_BYTES || author.length > WEB_CSS_BYTES) return WEB_CSS_LIMIT;
    struct Context c = {dom, out, 0, 0};
    for (uint16_t i = 1; i <= dom->count; ++i) {
        const struct web_dom_node *n = &dom->nodes[i];
        if (n->parent >= i || (i > 1 && !n->parent) || n->style >= dom->used ||
            n->classes >= dom->used || n->id >= dom->used) return WEB_CSS_ARGUMENT;
        for (unsigned p = 0; p < CSS_PROP_COUNT; ++p) out->ranks[i][p] = 0;
    }
    if (dom->strings[dom->used - 1] != 0) return WEB_CSS_ARGUMENT;
    if (!sheet(&c, ua, 1) || !sheet(&c, author, 2)) return WEB_CSS_LIMIT;
    for (uint16_t i = 1; i <= dom->count; ++i) {
        const uint16_t style = dom->nodes[i].style;
        if (style) {
            uint32_t n = 0;
            const char *s = dom->strings + style;
            while (s[n]) ++n;
            const struct Span inline_css = strip(out->scratch, s, n);
            if (!declarations(&c, inline_css, 3, 0, &i, 1)) return WEB_CSS_LIMIT;
        }
        for (unsigned p = 0; p < CSS_PROP_COUNT; ++p) {
            const uint32_t v = out->ranks[i][p] ? out->nodes[i].value[p] : UNSET;
            const uint16_t parent = dom->nodes[i].parent;
            uint32_t result = v;
            if (v == INHERIT || (v == UNSET && inherited(p)))
                result = parent ? out->nodes[parent].value[p] : defaults[p];
            else if (v == INITIAL || v == UNSET) result = defaults[p];
            if (result == CURRENT) result = out->nodes[i].value[CSS_COLOR];
            out->nodes[i].value[p] = result;
        }
    }
    out->count = dom->count;
    return WEB_CSS_OK;
}
