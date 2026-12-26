#include "web_dom.h"
#include "web_runtime.h"

struct Span { const uint8_t *p; uint32_t n; };
struct Tag {
    struct Span name, vals[11];
    unsigned closing, seen;
};
struct Parser {
    struct web_dom *dom;
    uint16_t stack[WEB_DOM_DEPTH_MAX + 1u];
    unsigned top;
};

static const char *const names[] = {
    [DOM_HEAD] = "head", [DOM_BODY] = "body", [DOM_TITLE] = "title",
    [DOM_H1] = "h1", [DOM_H2] = "h2", [DOM_H3] = "h3", [DOM_H4] = "h4",
    [DOM_H5] = "h5", [DOM_H6] = "h6", [DOM_P] = "p", [DOM_DIV] = "div",
    [DOM_SECTION] = "section", [DOM_UL] = "ul", [DOM_OL] = "ol", [DOM_LI] = "li",
    [DOM_A] = "a", [DOM_IMG] = "img", [DOM_BR] = "br", [DOM_EM] = "em",
    [DOM_STRONG] = "strong", [DOM_SPAN] = "span", [DOM_PRE] = "pre", [DOM_CODE] = "code",
    [DOM_FORM] = "form", [DOM_INPUT] = "input", [DOM_BUTTON] = "button", [DOM_LABEL] = "label"
};
static const char *const attributes[] = {"href", "src", "alt", "title", "id", "class", "style",
                                         "value", "type", "name", "placeholder"};
static const char *const opaque[] = {
    "script", "style", "iframe", "template", "textarea", "xmp", "noscript", "svg", "math"
};

static unsigned lower(unsigned c) { return c >= 'A' && c <= 'Z' ? c + 32u : c; }
static int alpha(unsigned c) { c = lower(c); return c >= 'a' && c <= 'z'; }
static int space(unsigned c) { return c == 32 || c == 9 || c == 10 || c == 12 || c == 13; }
static int namechar(unsigned c) { return alpha(c) || (c >= '0' && c <= '9') || c == '-' || c == ':'; }

static int strcmp_lower(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a != *b;
}

static int match(struct Span s, const char *name, int fold) {
    for (uint32_t i = 0; i < s.n; ++i)
        if (!name[i] || (fold ? lower(s.p[i]) : s.p[i]) != (unsigned char)name[i]) return 0;
    return !name[s.n];
}

const char *web_dom_tag_name(unsigned kind) {
    return kind < sizeof(names) / sizeof(*names) ? names[kind] : 0;
}

unsigned web_dom_kind(const char *name) {
    if (!name) return 0;
    for (unsigned i = DOM_HEAD; i < sizeof(names) / sizeof(*names); ++i)
        if (names[i] && !strcmp_lower(name, names[i])) return i;
    return 0;
}

static unsigned classify(struct Span name) {
    for (unsigned i = DOM_HEAD; i < sizeof(names) / sizeof(*names); ++i)
        if (match(name, names[i], 1)) return i;
    return 0;
}

/* Return bytes consumed, 0 for an ordinary literal '<', or -1 for a
 * truncated token (discard remainder instead of guessing attribute ends). */
static int tag(const uint8_t *s, uint32_t n, struct Tag *out) {
    uint32_t p = 1, start;
    struct Tag t = {0};
    if (p < n && s[p] == '/') { ++p; t.closing = 1; }
    if (p >= n || !alpha(s[p])) return 0;
    start = p;
    while (p < n && namechar(s[p])) ++p;
    const uint32_t end = p;
    /* The complete name must end at a delimiter, never classify a prefix. */
    while (p < n && !space(s[p]) && s[p] != '>' && s[p] != '/') ++p;
    if (p == end) t.name = (struct Span){s + start, p - start};
    while (p < n) {
        while (p < n && (space(s[p]) || s[p] == '/')) ++p;
        if (p == n) break;
        if (s[p] == '>') { *out = t; return (int)(p + 1u); }
        start = p;
        while (p < n && !space(s[p]) && s[p] != '>' && s[p] != '=' && s[p] != '/') ++p;
        if (p == start) { ++p; continue; }
        struct Span attr = {s + start, p - start}, val = {s + p, 0};
        while (p < n && space(s[p])) ++p;
        if (p < n && s[p] == '=') {
            do { ++p; } while (p < n && space(s[p]));
            if (p == n) break;
            if (s[p] == '"' || s[p] == '\'') {
                const uint8_t q = s[p++];
                start = p;
                while (p < n && s[p] != q) ++p;
                if (p == n) break;
                val = (struct Span){s + start, p - start};
                ++p;
            } else {
                start = p;
                while (p < n && !space(s[p]) && s[p] != '>') ++p;
                val = (struct Span){s + start, p - start};
            }
        }
        for (unsigned k = 0; k < sizeof(attributes) / sizeof(*attributes); ++k) {
            if (!(t.seen & (1u << k)) && match(attr, attributes[k], 1)) {
                t.seen |= 1u << k;
                t.vals[k] = val;
                break;
            }
        }
    }
    return -1;
}

static uint32_t opaque_end(const uint8_t *s, uint32_t n, const char *name, uint32_t *content) {
    for (uint32_t p = 0; n - p >= 3; ++p) {
        if (s[p] != '<' || s[p + 1] != '/') continue;
        uint32_t j = p + 2;
        while (j < n && namechar(s[j])) ++j;
        if (!match((struct Span){s + p + 2, j - p - 2}, name, 1)) continue;
        while (j < n && space(s[j])) ++j;
        if (j < n && s[j] == '>') {
            if (content) *content = p;
            return j + 1;
        }
    }
    if (content) *content = n;
    return n;
}

static uint32_t comment_end(const uint8_t *s, uint32_t n) {
    for (uint32_t p = 4; n - p >= 3; ++p)
        if (s[p] == '-' && s[p + 1] == '-' && s[p + 2] == '>') return p + 3;
    return n;
}

static uint32_t entity(const uint8_t *s, uint32_t n, uint32_t *value) {
    struct Named { const char *name; uint32_t scalar; };
    static const struct Named entities[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", 160}
    };
    uint32_t k = 1;
    for (; k < n && k < 18 && s[k] != ';'; ++k)
        if (!namechar(s[k]) && s[k] != '#') return 0;
    if (k >= n || k >= 18 || k <= 1 || s[k] != ';') return 0;
    if (s[1] == '#') {
        uint32_t p = 2, base = 10, x = 0;
        if (p < k && lower(s[p]) == 'x') { ++p; base = 16; }
        if (p == k) return 0;
        for (; p < k; ++p) {
            const unsigned c = lower(s[p]);
            const unsigned d = c >= '0' && c <= '9' ? c - '0' :
                               c >= 'a' && c <= 'f' ? c - 'a' + 10u : 16u;
            if (d >= base) return 0;
            if (x <= 0x10ffffu) x = x * base + d;
        }
        *value = !x || x > 0x10ffffu || (x >= 0xd800u && x <= 0xdfffu) ? 0xfffdu : x;
        return k + 1;
    }
    for (unsigned i = 0; i < sizeof(entities) / sizeof(*entities); ++i)
        if (match((struct Span){s + 1, k - 1}, entities[i].name, 0)) {
            *value = entities[i].scalar;
            return k + 1;
        }
    return 0;
}

static uint32_t encode(uint32_t x, uint8_t b[4]) {
    uint32_t n = x < 128 ? 1 : x < 2048 ? 2 : x < 65536 ? 3 : 4;
    for (uint32_t i = n - 1; i; --i) { b[i] = (uint8_t)(128u | (x & 63u)); x >>= 6; }
    static const uint8_t prefix[] = {0, 0, 192, 224, 240};
    b[0] = (uint8_t)(prefix[n] | x);
    return n;
}

static uint16_t store(struct web_dom *d, struct Span s) {
    const uint16_t start = d->used;
    uint32_t pos = start;
    for (uint32_t i = 0; i < s.n;) {
        uint32_t scalar, take = s.p[i] == '&' ? entity(s.p + i, s.n - i, &scalar) : 0;
        uint8_t b[4];
        uint32_t emit = take ? encode(scalar, b) : 1;
        if (!take) { b[0] = s.p[i]; take = 1; }
        if (emit >= WEB_DOM_TEXT_MAX - pos) return 0;
        for (uint32_t j = 0; j < emit; ++j) d->strings[pos++] = (char)b[j];
        i += take;
    }
    if (pos == WEB_DOM_TEXT_MAX) return 0;
    d->strings[pos++] = 0;
    d->used = (uint16_t)pos;
    return start;
}

static struct web_dom_node *add(struct Parser *p, unsigned kind) {
    struct web_dom *d = p->dom;
    if (d->count >= WEB_DOM_NODE_MAX) return 0;
    uint16_t id = ++d->count, parent = p->stack[p->top];
    struct web_dom_node *node = &d->nodes[id], *owner = &d->nodes[parent];
    *node = (struct web_dom_node){0};
    node->kind = (uint16_t)kind;
    node->parent = parent;
    if (owner->last_child) d->nodes[owner->last_child].next = id;
    else owner->first_child = id;
    owner->last_child = id;
    return node;
}

static void close(struct Parser *p, unsigned k, int list_scope) {
    for (unsigned i = p->top; i; --i) {
        unsigned open = p->dom->nodes[p->stack[i]].kind;
        if (open == k) { p->top = i - 1; break; }
        if (list_scope && (open == DOM_UL || open == DOM_OL)) break;
    }
}

static int block(unsigned k) {
    return (k >= DOM_H1 && k <= DOM_H6) || k == DOM_P || k == DOM_DIV ||
           k == DOM_SECTION || k == DOM_UL || k == DOM_OL || k == DOM_LI || k == DOM_PRE || k == DOM_FORM;
}
static int open_node(struct Parser *p, unsigned k, const struct Tag *t) {
    if (block(k)) close(p, DOM_P, 0);
    if (k == DOM_LI || k == DOM_A) close(p, k, k == DOM_LI);
    if (k == DOM_BUTTON) close(p, k, 0);          /* a button never holds another */
    const int push = k != DOM_IMG && k != DOM_BR && k != DOM_INPUT;
    if (push && p->top == WEB_DOM_DEPTH_MAX) return 0;
    struct web_dom_node *node = add(p, k);
    if (!node) return 0;
    uint16_t *fields[] = {&node->href, &node->src, &node->alt, &node->title,
                          &node->id, &node->classes, &node->style,
                          &node->value, &node->type, &node->name, &node->placeholder};
    /* href, src, alt and title as before; id, class and style everywhere;
       value, type and name on controls, placeholder on inputs */
    const unsigned eligible = (k == DOM_A ? 9u : k == DOM_IMG ? 14u : 8u) | 112u |
                              (k == DOM_INPUT ? 0x780u : k == DOM_BUTTON ? 0x380u : 0u);
    for (unsigned i = 0; i < sizeof(fields) / sizeof(*fields); ++i)
        if ((t->seen & eligible & (1u << i)) && !(*fields[i] = store(p->dom, t->vals[i])))
            return 0;
    if (push) p->stack[++p->top] = p->dom->count;
    return 1;
}

enum web_dom_result web_dom_parse(const void *input, uint32_t n, struct web_dom *out) {
    if (!out) return WEB_DOM_ARGUMENT;
    out->count = out->used = 0;
    if (!input && n) return WEB_DOM_ARGUMENT;
    if (n > WEB_DOM_INPUT_MAX) return WEB_DOM_LIMIT;
    const uint8_t *s = input;
    for (uint32_t i = 0; i < n;) {
        uint32_t scalar;
        int32_t k = kos_web_utf8(s + i, n - i, &scalar);
        if (k <= 0 || !scalar) return WEB_DOM_INVALID_UTF8;
        i += (uint32_t)k;
    }
    out->count = out->used = 1;
    out->strings[0] = 0;
    out->nodes[1] = (struct web_dom_node){.kind = DOM_ROOT};
    struct Parser p = {.dom = out, .stack = {1}};
    uint32_t i = n >= 3 && s[0] == 0xef && s[1] == 0xbb && s[2] == 0xbf ? 3 : 0;
    while (i < n) {
        if (s[i] == '<') {
            const uint32_t left = n - i;
            if (left >= 4 && s[i+1] == '!' && s[i+2] == '-' && s[i+3] == '-') {
                i += comment_end(s + i, left);
                continue;
            }
            if (left >= 2 && s[i+1] == '!') {
                while (i < n && s[i++] != '>') {}
                continue;
            }
            struct Tag t;
            int k = tag(s + i, left, &t);
            if (k < 0) break;
            if (k > 0) {
                i += (uint32_t)k;
                const char *raw = 0;
                for (unsigned j = 0; j < sizeof(opaque) / sizeof(*opaque); ++j)
                    if (match(t.name, opaque[j], 1)) { raw = opaque[j]; break; }
                if (raw && !t.closing) i += opaque_end(s + i, n - i, raw, 0);
                unsigned kind = classify(t.name);
                if (!kind) continue;
                if (t.closing) close(&p, kind, kind == DOM_LI);
                else {
                    if (!open_node(&p, kind, &t)) goto limit;
                    if (kind == DOM_TITLE) {
                        uint32_t content = 0;
                        const uint32_t tail = opaque_end(s + i, n - i, "title", &content);
                        if (content) {
                            struct web_dom_node *node = add(&p, DOM_TEXT);
                            if (!node || !(node->text = store(out, (struct Span){s + i, content})))
                                goto limit;
                        }
                        close(&p, DOM_TITLE, 0);
                        i += tail;
                    }
                }
                continue;
            }
        }
        uint32_t start = i++;
        while (i < n && s[i] != '<') ++i;
        struct web_dom_node *node = add(&p, DOM_TEXT);
        if (!node || !(node->text = store(out, (struct Span){s + start, i - start}))) goto limit;
    }
    return WEB_DOM_OK;
limit:
    out->count = out->used = 0;
    return WEB_DOM_LIMIT;
}
