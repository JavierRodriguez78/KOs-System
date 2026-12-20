#include "web_layout.h"
#include "web_runtime.h"
#include "web_font.h"

struct LayoutContext {
    const struct web_dom *dom;
    const struct web_css *css;
    struct web_layout *out;
    web_layout_image_fn image;
    void *image_ctx;
    int bad;
};
struct Flow { int left, right, x, y, line, gap; uint16_t link; uint32_t background; };

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }
static int space(unsigned c) { return c == 32 || c == 9 || c == 10 || c == 12 || c == 13; }

static int block(unsigned k) {
    return k == DOM_BODY || k == DOM_DIV || k == DOM_SECTION || k == DOM_P ||
           k == DOM_UL || k == DOM_OL || k == DOM_LI || k == DOM_PRE ||
           (k >= DOM_H1 && k <= DOM_H6);
}
static struct web_paint *append(struct LayoutContext *c, struct Flow *f, int kind) {
    if (c->bad || c->out->count >= WEB_PAINT_LIMIT || f->y >= WEB_LAYOUT_MAX_HEIGHT) {
        c->bad = 1;
        return 0;
    }
    struct web_paint *o = &c->out->ops[c->out->count++];
    *o = (struct web_paint){0};
    o->kind = (uint8_t)kind;
    o->left = (int16_t)f->left;
    o->right = (int16_t)f->right;
    return o;
}
static void newline(struct LayoutContext *c, struct Flow *f, int empty) {
    const int height = f->line ? f->line : empty;
    if (height >= WEB_LAYOUT_MAX_HEIGHT - f->y) c->bad = 1;
    else f->y += height;
    f->x = f->left;
    f->line = f->gap = 0;
}
static int font_size(const uint32_t *v) { return min(48, max(8, (int)v[CSS_FONT_SIZE])); }
static void glyph(struct LayoutContext *c, struct Flow *f, uint32_t ch, const uint32_t *v) {
    const int h = font_size(v), w = h / 2;
    if (f->x != f->left && f->x + w > f->right) newline(c, f, 0);
    if (f->y + h >= WEB_LAYOUT_MAX_HEIGHT) { c->bad = 1; return; }
    struct web_paint *o = append(c, f, WEB_PAINT_GLYPH);
    if (!o) return;
    o->x = (int16_t)f->x; o->y = (int16_t)f->y;
    o->w = (int16_t)w; o->h = (int16_t)h; o->link = f->link;
    o->character = ch;
    o->bold = v[CSS_FONT_WEIGHT] >= 600;
    o->color = v[CSS_COLOR];
    o->background = f->background;
    f->x += w;
    f->line = max(f->line, h + 4);
}
static void words(struct LayoutContext *c, struct Flow *f, const char *s, const uint32_t *v) {
    const int w = font_size(v) / 2;
    for (uint32_t p = 0; s[p] && !c->bad;) {
        if (space((unsigned char)s[p])) { f->gap = 1; ++p; continue; }
        uint32_t end = p;
        int chars = 0;
        while (s[end] && !space((unsigned char)s[end])) {
            if (((unsigned char)s[end] & 0xc0u) != 0x80u) ++chars;
            ++end;
        }
        if (f->x != f->left && (f->gap || chars * w <= f->right - f->left) &&
            ((f->gap ? 1 : 0) + chars) * w > f->right - f->x) newline(c, f, 0);
        if (f->gap && f->x != f->left) glyph(c, f, ' ', v);
        f->gap = 0;
        while (p < end && !c->bad) {
            uint32_t scalar;
            int32_t n = kos_web_utf8((const uint8_t *)s + p, end - p, &scalar);
            if (n <= 0) { c->bad = 1; return; }
            glyph(c, f, scalar, v);
            p += (uint32_t)n;
        }
    }
}

static void image(struct LayoutContext *c, struct Flow *f, const struct web_image *img,
                  const uint32_t *v) {
    const int w = min((int)img->width, f->right - f->left);
    const int h = max(1, (int)img->height * w / img->width);
    const int gap = f->gap ? font_size(v) / 2 : 0;
    if (f->x != f->left && f->x + w + gap > f->right) newline(c, f, 0);
    if (f->gap && f->x != f->left) glyph(c, f, ' ', v);
    f->gap = 0;
    if (f->y + h >= WEB_LAYOUT_MAX_HEIGHT) { c->bad = 1; return; }
    struct web_paint *o = append(c, f, WEB_PAINT_IMAGE);
    if (!o) return;
    o->x = (int16_t)f->x; o->y = (int16_t)f->y;
    o->w = (int16_t)w; o->h = (int16_t)h; o->link = f->link;
    o->image = img;
    f->x += w;
    f->line = max(f->line, h + 4);
}

static void walk(struct LayoutContext *c, struct Flow *f, uint16_t node, unsigned depth) {
    if (depth > WEB_DOM_DEPTH_MAX + 1u) { c->bad = 1; return; }
    for (; node && !c->bad;) {
        if (node > c->dom->count) { c->bad = 1; break; }
        const struct web_dom_node *n = &c->dom->nodes[node];
        if ((n->next && n->next <= node) || (n->first_child && n->first_child <= node) ||
            n->text >= c->dom->used || n->alt >= c->dom->used || n->src >= c->dom->used) { c->bad = 1; break; }
        const uint32_t *v = c->css->nodes[node].value;
        const unsigned k = n->kind;
        if (k == DOM_TEXT) words(c, f, c->dom->strings + n->text, v);
        else if (k == DOM_BR) newline(c, f, font_size(v) + 4);
        else if (k == DOM_IMG) {
            const struct web_image *img = c->image && n->src ?
                c->image(c->image_ctx, c->dom->strings + n->src) : 0;
            if (img && img->width && img->height &&
                img->width <= WEB_IMAGE_MAX_WIDTH && img->height <= WEB_IMAGE_MAX_HEIGHT)
                image(c, f, img, v);
            else words(c, f, n->alt ? c->dom->strings + n->alt : "[image]", v);
        } else if (block(k)) {
            newline(c, f, 0);
            const int wide = f->right - f->left;
            const int margin = min((int)v[CSS_MARGIN], (wide - 1) / 2);
            const int bw = wide - margin * 2;
            const int border = min((int)v[CSS_BORDER_WIDTH], min(24, (bw - 1) / 2));
            const int padding = min((int)v[CSS_PADDING], (bw - 2*border - 1) / 2);
            const int inset = border + padding;
            const int x = f->left + margin, y = f->y + margin;
            if (y + inset >= WEB_LAYOUT_MAX_HEIGHT) { c->bad = 1; break; }
            struct web_paint *box = append(c, f, WEB_PAINT_BOX);
            if (!box) break;
            box->x = (int16_t)x; box->w = (int16_t)bw; box->y = (int16_t)y;
            box->border = (uint8_t)border;
            box->color = v[CSS_BORDER_COLOR]; box->background = v[CSS_BACKGROUND_COLOR];
            struct Flow child = {x + inset, x + bw - inset, x + inset, y + inset, 0, 0,
                                 f->link, WEB_CSS_TRANSPARENT};
            if (k == DOM_LI) words(c, &child, "- ", v);
            walk(c, &child, n->first_child, depth + 1u);
            newline(c, &child, 0);
            const int end = child.y + inset + margin;
            if (end >= WEB_LAYOUT_MAX_HEIGHT) { c->bad = 1; break; }
            box->h = (int16_t)(end - margin - y);
            f->y = end;
        } else if (k != DOM_HEAD && k != DOM_TITLE) {
            const uint16_t link = f->link;
            const uint32_t bg = f->background;
            if (k == DOM_A && n->href) f->link = node;
            if (v[CSS_BACKGROUND_COLOR] != WEB_CSS_TRANSPARENT)
                f->background = v[CSS_BACKGROUND_COLOR];
            walk(c, f, n->first_child, depth + 1u);
            f->background = bg;
            f->link = link;
        }
        node = n->next;
    }
}
enum web_layout_result web_layout_build(const struct web_dom *dom, const struct web_css *css,
                                         int width, struct web_layout *out) {
    return web_layout_build_media(dom, css, width, out, 0, 0);
}
enum web_layout_result web_layout_build_media(const struct web_dom *dom, const struct web_css *css,
    int width, struct web_layout *out, web_layout_image_fn resolve, void *ctx_image) {
    if (!out) return WEB_LAYOUT_ARGUMENT;
    out->count = out->height = out->width = 0;
    if (!dom || !css || !dom->count || dom->count > WEB_DOM_NODE_MAX ||
        css->count != dom->count || !dom->used || dom->used > WEB_DOM_TEXT_MAX ||
        dom->strings[dom->used - 1] != 0 || width < 32 || width > WEB_LAYOUT_MAX_WIDTH)
        return WEB_LAYOUT_ARGUMENT;
    struct LayoutContext ctx = {dom, css, out, resolve, ctx_image, 0};
    struct Flow f = {0, width, 0, 0, 0, 0, 0, WEB_CSS_TRANSPARENT};
    walk(&ctx, &f, dom->nodes[1].first_child, 1);
    newline(&ctx, &f, 0);
    if (ctx.bad) { out->count = 0; return WEB_LAYOUT_LIMIT; }
    out->width = (int16_t)width;
    out->height = (int16_t)f.y;
    return WEB_LAYOUT_OK;
}

int web_layout_scroll(const struct web_layout *layout, int height, int requested) {
    if (!layout || height < 1) return 0;
    return min(max(0, requested), max(0, layout->height - height));
}
static int valid_port(struct web_viewport port) {
    return port.x >= 0 && port.y >= 0 && port.x <= WEB_LAYOUT_MAX_WIDTH &&
        port.y <= WEB_LAYOUT_MAX_WIDTH && port.w > 0 && port.h > 0 &&
        port.w <= WEB_LAYOUT_MAX_WIDTH && port.h <= WEB_LAYOUT_MAX_WIDTH;
}
uint16_t web_layout_hit(const struct web_layout *layout, struct web_viewport port,
                        int scroll, int x, int y) {
    if (!layout || !valid_port(port) || x < port.x || x >= port.x + port.w ||
        y < port.y || y >= port.y + port.h || layout->count > WEB_PAINT_LIMIT) return 0;
    x -= port.x;
    y = y - port.y + web_layout_scroll(layout, port.h, scroll);
    for (uint16_t i = layout->count; i;) {
        const struct web_paint *o = &layout->ops[--i];
        if (o->link && x >= max(o->left, o->x) && x < min(o->right, o->x + o->w) &&
            y >= o->y && y < o->y + o->h) return o->link;
    }
    return 0;
}
int web_layout_anchor_y(const struct web_layout *layout, uint16_t link) {
    if (!layout || !link || layout->count > WEB_PAINT_LIMIT) return -1;
    for (uint16_t i = 0; i < layout->count; ++i)
        if (layout->ops[i].link == link) return layout->ops[i].y;
    return -1;
}

static void fill(struct web_surface s, int l, int t, int r, int b, uint32_t color) {
    if (color == WEB_CSS_TRANSPARENT) return;
    for (int y = t; y < b; ++y)
        for (int x = l; x < r; ++x) s.pixels[y * s.w + x] = color;
}
static uint32_t blend(uint32_t source, uint32_t base) {
    const uint32_t a = source >> 24;
    if (a == 255) return source & 0x00ffffffu;
    if (a == 0) return base;
    uint32_t out = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        const uint32_t fg = (source >> shift) & 255u, bg = (base >> shift) & 255u;
        out |= ((fg * a + bg * (255u - a) + 127u) / 255u) << shift;
    }
    return out;
}

int web_layout_paint(const struct web_layout *layout, struct web_viewport port,
                     int scroll, uint16_t focused, struct web_surface s, const uint8_t font[96][8]) {
    if (!layout || !font || !s.pixels || !valid_port(port) || layout->count > WEB_PAINT_LIMIT ||
        s.w <= 0 || s.h <= 0 || s.w > WEB_LAYOUT_MAX_WIDTH || s.h > WEB_LAYOUT_MAX_WIDTH ||
        port.x + port.w > s.w || port.y + port.h > s.h) return 0;
    const int off = port.y - web_layout_scroll(layout, port.h, scroll);
    for (uint16_t i = 0; i < layout->count; ++i) {
        const struct web_paint *o = &layout->ops[i];
        const int ox = port.x + o->x, oy = off + o->y;
        const int l = max(port.x, max(ox, port.x + o->left));
        const int t = max(port.y, oy);
        const int r = min(port.x + port.w, min(ox + o->w, port.x + o->right));
        const int b = min(port.y + port.h, oy + o->h);
        if (l >= r || t >= b) continue;
        if (o->kind == WEB_PAINT_BOX) {
            fill(s, l, t, r, b, o->background);
            if (o->border) {
                fill(s, l, t, r, min(b, oy + o->border), o->color);
                fill(s, l, max(t, oy + o->h - o->border), r, b, o->color);
                fill(s, l, t, min(r, ox + o->border), b, o->color);
                fill(s, max(l, ox + o->w - o->border), t, r, b, o->color);
            }
        } else if (o->kind == WEB_PAINT_IMAGE && o->image) {
            const struct web_image *img = o->image;
            for (int y = t; y < b; ++y)
                for (int x = l; x < r; ++x) {
                    const unsigned px = (unsigned)(x - ox) * img->width / (unsigned)o->w;
                    const unsigned py = (unsigned)(y - oy) * img->height / (unsigned)o->h;
                    uint32_t *to = &s.pixels[y * s.w + x];
                    *to = blend(img->pixels[py * img->width + px], *to);
                }
            if (focused && o->link == focused) fill(s, l, max(t, b - 2), r, b, 0x375979);
        } else if (o->kind == WEB_PAINT_GLYPH) {
            const int focus = focused && o->link == focused;
            fill(s, l, t, r, b, focus ? 0x375979u : o->background);
            const uint8_t *g = web_font_glyph(o->character, font);
            for (int y = t; y < b; ++y)
                for (int x = l; x < r; ++x) {
                    const unsigned bit = (unsigned)((x - ox) * 8 / o->w);
                    const unsigned row = (unsigned)((y - oy) * 8 / o->h);
                    const unsigned mask = (1u << bit) | (o->bold && bit ? (1u << (bit-1)) : 0u);
                    if (g[row] & mask) s.pixels[y * s.w + x] = focus ? 0xffffffu : o->color;
                }
        }
    }
    return 1;
}
