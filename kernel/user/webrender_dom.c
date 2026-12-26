/* The renderer's DOM as records, and back (webrender_dom.h) */
#include "webrender_dom.h"

#define FIELD '\x1f'
#define RECORD '\x1e'
#define ATTRS 11u

static uint16_t *field(struct web_dom_node *n, unsigned i) {
    uint16_t *const f[ATTRS] = {&n->href, &n->src, &n->alt, &n->title, &n->id, &n->classes, &n->style,
                                &n->value, &n->type, &n->name, &n->placeholder};
    return f[i];
}

/* --- out ------------------------------------------------------------------ */

struct Out { char *p; uint32_t n, cap; int full; };

static void put(struct Out *o, char c) {
    if (o->n >= o->cap) { o->full = 1; return; }
    o->p[o->n++] = c;
}
static void put_text(struct Out *o, const char *s) {
    for (; *s; ++s) {
        const unsigned char c = (unsigned char)*s;
        put(o, c < 0x20 && c != '\t' && c != '\n' && c != '\r' ? ' ' : (char)c);   /* never a separator */
    }
}
static void put_number(struct Out *o, unsigned v) {
    char d[8];
    int k = 0;
    do { d[k++] = (char)('0' + v % 10u); v /= 10u; } while (v && k < 8);
    while (k) put(o, d[--k]);
}

uint32_t webdom_records(const struct web_dom *dom, char *out, uint32_t cap) {
    struct Out o = {out, 0, cap, 0};
    uint16_t depth[WEB_DOM_NODE_MAX + 1u];
    if (!dom || !dom->count) return 0;
    depth[1] = 0;
    for (uint16_t i = 2; i <= dom->count; ++i) {
        const struct web_dom_node *n = &dom->nodes[i];
        if (!n->parent || n->parent >= i) return 0;
        depth[i] = (uint16_t)(depth[n->parent] + 1u);
        if (o.n) put(&o, RECORD);
        put_number(&o, depth[i]);
        put(&o, FIELD);
        if (n->kind == DOM_TEXT) {
            put_text(&o, "#text");
            put(&o, FIELD);
            if (n->text) put_text(&o, dom->strings + n->text);
            continue;
        }
        const char *tag = web_dom_tag_name(n->kind);
        put_text(&o, tag ? tag : "span");
        put(&o, FIELD);
        for (unsigned a = 0; a < ATTRS; ++a) {
            put(&o, FIELD);
            const uint16_t at = *field((struct web_dom_node *)n, a);
            if (at) { put(&o, '='); put_text(&o, dom->strings + at); }
        }
    }
    return o.full ? 0 : o.n;
}

/* --- in ------------------------------------------------------------------- */

struct Span { const char *p; uint32_t n; };

static int store(struct web_dom *d, struct Span s, uint16_t *at) {
    if (d->used + s.n + 1u > WEB_DOM_TEXT_MAX) return 0;
    *at = d->used;
    for (uint32_t i = 0; i < s.n; ++i) d->strings[d->used + i] = s.p[i] ? s.p[i] : ' ';
    d->used = (uint16_t)(d->used + s.n);
    d->strings[d->used++] = 0;
    return 1;
}

static int same(struct Span s, const char *z) {
    uint32_t i = 0;
    for (; i < s.n; ++i) if (!z[i] || s.p[i] != z[i]) return 0;
    return !z[i];
}

/* UTF-8 the DOM accepts: whole sequences, no NUL, no surrogates */
static int utf8(struct Span s) {
    for (uint32_t i = 0; i < s.n;) {
        const unsigned char c = (unsigned char)s.p[i];
        uint32_t k = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
        if (!k || !c || i + k > s.n) return 0;
        for (uint32_t j = 1; j < k; ++j) if (((unsigned char)s.p[i + j] & 0xc0) != 0x80) return 0;
        if (k == 2 && c < 0xc2) return 0;
        if (k == 3) {
            const unsigned char d = (unsigned char)s.p[i + 1];
            if ((c == 0xe0 && d < 0xa0) || (c == 0xed && d >= 0xa0)) return 0;
        }
        if (k == 4) {
            const unsigned char d = (unsigned char)s.p[i + 1];
            if ((c == 0xf0 && d < 0x90) || c > 0xf4 || (c == 0xf4 && d >= 0x90)) return 0;
        }
        i += k;
    }
    return 1;
}

int webdom_from_records(struct web_dom *d, const char *s, uint32_t n) {
    if (!d) return 0;
    d->count = d->used = 1;
    d->strings[0] = 0;
    d->nodes[1] = (struct web_dom_node){.kind = DOM_ROOT};
    /* stack[k]: the node a record of depth k + 1 goes in (a dropped element
       passes its parent down) */
    uint16_t stack[WEB_DOM_DEPTH_MAX + 2u];
    unsigned top = 0;
    stack[0] = 1;
    int cut = 0;
    if (!s && n) return 0;
    for (uint32_t i = 0; i < n && !cut;) {
        uint32_t end = i;
        while (end < n && s[end] != RECORD) ++end;
        struct Span f[3 + ATTRS];
        unsigned count = 0;
        for (uint32_t p = i; count < 3 + ATTRS;) {
            uint32_t q = p;
            while (q < end && s[q] != FIELD) ++q;
            f[count++] = (struct Span){s + p, q - p};
            if (q >= end) break;
            p = q + 1;
        }
        i = end + 1;
        if (count < 2) continue;
        unsigned depth = 0;
        for (uint32_t k = 0; k < f[0].n; ++k) {
            if (f[0].p[k] < '0' || f[0].p[k] > '9' || depth > 1000u) { depth = 0; break; }
            depth = depth * 10u + (unsigned)(f[0].p[k] - '0');
        }
        if (!depth || depth > top + 1u || depth > WEB_DOM_DEPTH_MAX) continue;   /* out of order, or too deep */
        top = depth - 1u;
        const uint16_t parent = stack[top];
        const int text = same(f[1], "#text");
        char tag[16];
        unsigned kind = 0;
        if (text) kind = DOM_TEXT;
        else if (f[1].n < sizeof tag) {
            for (uint32_t k = 0; k < f[1].n; ++k) tag[k] = f[1].p[k];
            tag[f[1].n] = 0;
            kind = web_dom_kind(tag);
            if (kind == DOM_ROOT || kind == DOM_TEXT) kind = 0;
        }
        if (!kind) { stack[++top] = parent; continue; }        /* not kept: its children go to its parent */
        if (d->count >= WEB_DOM_NODE_MAX) { cut = 1; break; }
        struct web_dom_node node = {0};
        node.kind = (uint16_t)kind;
        node.parent = parent;
        int ok = 1;
        if (text) {
            const struct Span t = count > 2 ? f[2] : (struct Span){"", 0};
            if (!utf8(t)) { stack[++top] = parent; continue; }     /* dropped, not trusted */
            ok = store(d, t, &node.text);
        } else
            for (unsigned a = 0; a < ATTRS && ok; ++a) {
                if (3 + a >= count || !f[3 + a].n || f[3 + a].p[0] != '=') continue;
                const struct Span v = {f[3 + a].p + 1, f[3 + a].n - 1};
                if (!utf8(v)) continue;                             /* dropped, not trusted */
                ok = store(d, v, field(&node, a));
            }
        if (!ok) { cut = 1; break; }
        const uint16_t id = ++d->count;
        d->nodes[id] = node;
        struct web_dom_node *owner = &d->nodes[parent];
        if (owner->last_child) d->nodes[owner->last_child].next = id;
        else owner->first_child = id;
        owner->last_child = id;
        /* Children of a text node or an image are kept and never drawn */
        stack[++top] = id;
    }
    return cut ? 2 : 1;
}
