/* Geometry stage of libgfx3d: transform, clip, project, cull, then hand the
 * triangles to the rasterizer (see <kos/gfx3d.h> and kernel/docs/gfx3d.md).
 *
 * Vertices are transformed by projection * view * model into clip space.
 * Triangles are clipped there, against w >= G3D_W_MIN and the six planes of
 * the view volume, before anything is divided by w: a triangle crossing the
 * near plane is cut where it crosses, and no division by zero or by a
 * negative w can happen. The polygon left is projected to 24.8 screen
 * positions inside the target, culled by its winding on screen and drawn as
 * a fan of triangles. */

#include "g3d_internal.h"
#include "g3d_device.h"

/* ------------------------------------------------------------------ clipping */

/* Signed distance to clip plane p: >= 0 inside */
enum { PLANE_W, PLANE_NEAR, PLANE_FAR, PLANE_LEFT, PLANE_RIGHT, PLANE_BOTTOM, PLANE_TOP, PLANE_COUNT };

static int64_t plane_dist(const g3d_cvert_t* v, int p) {
    switch (p) {
    case PLANE_W:      return (int64_t)v->w - G3D_W_MIN;
    case PLANE_NEAR:   return (int64_t)v->z;
    case PLANE_FAR:    return (int64_t)v->w - v->z;
    case PLANE_LEFT:   return (int64_t)v->w + v->x;
    case PLANE_RIGHT:  return (int64_t)v->w - v->x;
    case PLANE_BOTTOM: return (int64_t)v->w + v->y;
    default:           return (int64_t)v->w - v->y;
    }
}

static uint32_t outcode(const g3d_cvert_t* v) {
    uint32_t c = 0;
    for (int p = 0; p < PLANE_COUNT; ++p) c |= (uint32_t)(plane_dist(v, p) < 0) << p;
    return c;
}

/* Fraction along an edge, 0..1 in T_BITS bits. Distances are differences of
   32-bit values (< 2^33), so d << T_BITS and (b - a) * t stay in 64 bits. */
#define T_BITS 28

static int32_t lerp(int32_t a, int32_t b, int64_t t) {
    return g3d_sat32((int64_t)a + ((((int64_t)b - a) * t) >> T_BITS));
}

/* The point where edge in -> out crosses plane p. Always computed from the
   inside end, so it does not depend on the order the edge was walked. */
static void intersect(g3d_cvert_t* r, const g3d_cvert_t* in, const g3d_cvert_t* out, int p) {
    const int64_t din = plane_dist(in, p), dout = plane_dist(out, p);   /* din >= 0 > dout */
    const int64_t t = g3d_div64(din << T_BITS, din - dout);
    r->x = lerp(in->x, out->x, t);
    r->y = lerp(in->y, out->y, t);
    r->z = lerp(in->z, out->z, t);
    r->w = lerp(in->w, out->w, t);
    for (int k = 0; k < G3D_NATTR; ++k) r->a[k] = lerp(in->a[k], out->a[k], t);
    r->u = lerp(in->u, out->u, t);
    r->v = lerp(in->v, out->v, t);
    /* Put the corner exactly on the plane: rounding must not leave it out */
    switch (p) {
    case PLANE_W:      if (r->w < G3D_W_MIN) r->w = G3D_W_MIN; break;
    case PLANE_NEAR:   r->z = 0; break;
    case PLANE_FAR:    r->z = r->w; break;
    case PLANE_LEFT:   r->x = -r->w; break;
    case PLANE_RIGHT:  r->x = r->w; break;
    case PLANE_BOTTOM: r->y = -r->w; break;
    default:           r->y = r->w; break;
    }
}

/* Sutherland-Hodgman against one plane: n corners in, the count out */
static uint32_t clip_plane(const g3d_cvert_t* in, uint32_t n, g3d_cvert_t* out, int p) {
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const g3d_cvert_t* a = &in[i];
        const g3d_cvert_t* b = &in[(i + 1) % n];
        const int a_in = plane_dist(a, p) >= 0, b_in = plane_dist(b, p) >= 0;
        if (a_in) out[m++] = *a;
        if (a_in != b_in) {
            if (a_in) intersect(&out[m++], a, b, p);
            else intersect(&out[m++], b, a, p);
        }
    }
    return m;
}

/* x * scale / w, clamped to 0..limit: w >= G3D_W_MIN after clipping */
static int32_t to_screen(int64_t num, int64_t w, int64_t scale, int32_t limit) {
    if (w < G3D_W_MIN) w = G3D_W_MIN;
    if (num < 0) num = 0;
    int64_t v = g3d_div64(num * scale, w);
    if (v > limit) v = limit;
    return (int32_t)v;
}

uint32_t g3d_clip_project(const g3d_cvert_t* c0, const g3d_cvert_t* c1, const g3d_cvert_t* c2,
                          uint32_t width, uint32_t height, g3d_rvert_t out[G3D_MAX_POLY]) {
    const uint32_t o0 = outcode(c0), o1 = outcode(c1), o2 = outcode(c2);
    if (o0 & o1 & o2) return 0;                   /* all corners outside one plane */

    g3d_cvert_t buf[2][G3D_MAX_POLY];
    buf[0][0] = *c0; buf[0][1] = *c1; buf[0][2] = *c2;
    uint32_t n = 3, cur = 0;
    const uint32_t crossed = o0 | o1 | o2;
    for (int p = 0; p < PLANE_COUNT && n; ++p) {
        if (!(crossed & (1u << p))) continue;     /* every corner inside this plane */
        n = clip_plane(buf[cur], n, buf[cur ^ 1u], p);
        cur ^= 1u;
    }
    if (n < 3) return 0;

    /* Viewport: NDC -1..1 to 0..width (x) and 1..-1 to 0..height (y), 24.8 */
    const int32_t xmax = (int32_t)width * G3D_SUB_ONE, ymax = (int32_t)height * G3D_SUB_ONE;
    for (uint32_t i = 0; i < n; ++i) {
        const g3d_cvert_t* v = &buf[cur][i];
        out[i].x = to_screen((int64_t)v->x + v->w, v->w, (int64_t)width * (G3D_SUB_ONE / 2), xmax);
        out[i].y = to_screen((int64_t)v->w - v->y, v->w, (int64_t)height * (G3D_SUB_ONE / 2), ymax);
        out[i].z = (uint32_t)to_screen(v->z, v->w, G3D_DEPTH_ONE, (int32_t)G3D_DEPTH_ONE);   /* z / w */
        for (int k = 0; k < G3D_NATTR; ++k) out[i].a[k] = v->a[k];
        out[i].w = v->w < G3D_W_MIN ? G3D_W_MIN : v->w;
        out[i].u = v->u;
        out[i].v = v->v;
        out[i].q = 0;
        out[i].tu = out[i].tv = 0;
    }
    return n;
}

/* floor(a / b) for b > 0 */
static int64_t floor_div(int64_t a, int64_t b) {
    int64_t q = g3d_div64(a, b);
    if (q * b > a) --q;
    return q;
}

/* Texel coordinates of one axis: c (16.16, 1.0 = the texture) times size,
   moved by whole repeats so the smallest is in [size, 2 * size) texels,
   and kept within G3D_TEX_SPAN texels of it */
static void texel_axis(g3d_rvert_t* p, uint32_t n, uint32_t size, int axis) {
    int64_t t[G3D_MAX_POLY], lo = 0;
    for (uint32_t i = 0; i < n; ++i) {
        t[i] = (int64_t)(axis ? p[i].v : p[i].u) * size;     /* texel units, 16.16 */
        if (i == 0 || t[i] < lo) lo = t[i];
    }
    const int64_t repeat = (int64_t)size << 16;
    const int64_t base = (floor_div(lo, repeat) - 1) * repeat;
    const int64_t limit = (int64_t)G3D_TEX_SPAN << 16;
    for (uint32_t i = 0; i < n; ++i) {
        int64_t v = t[i] - base;                              /* >= repeat */
        if (v > limit) v = limit;
        if (axis) p[i].tv = (int32_t)v; else p[i].tu = (int32_t)v;
    }
}

void g3d_prepare_texture(g3d_rvert_t* p, uint32_t n, const kos_g3d_texture_t* tex) {
    int32_t wmin = p[0].w;
    for (uint32_t i = 1; i < n; ++i) if (p[i].w < wmin) wmin = p[i].w;
    for (uint32_t i = 0; i < n; ++i) {
        int64_t q = g3d_div64((int64_t)wmin << G3D_Q_BITS, p[i].w);   /* 2^24 * w_min / w */
        p[i].q = q < 1 ? 1u : (uint32_t)q;
    }
    texel_axis(p, n, tex->width, 0);
    texel_axis(p, n, tex->height, 1);
}

/* ------------------------------------------------------------------ drawing */

static void update_mvp(kos_g3d_context_t* ctx) {
    if (!ctx->mvp_dirty) return;
    kos_g3d_mat4_t pv;
    kos_g3d_mat4_mul(&pv, &ctx->projection, &ctx->view);
    kos_g3d_mat4_mul(&ctx->mvp, &pv, &ctx->model);
    ctx->mvp_dirty = 0;
}

static void transform(const kos_g3d_mat4_t* m, const kos_g3d_vertex_t* v, g3d_cvert_t* out) {
    int32_t* dst[4] = { &out->x, &out->y, &out->z, &out->w };
    for (int r = 0; r < 4; ++r) {
        const kos_fx* row = &m->m[r * 4];
        const int64_t s = (int64_t)row[0] * v->x + (int64_t)row[1] * v->y + (int64_t)row[2] * v->z;
        *dst[r] = g3d_sat32(((s + KOS_FX_HALF) >> KOS_FX_SHIFT) + row[3]);
    }
    out->a[G3D_ATTR_R] = (int32_t)((v->color >> 16) & 0xFFu) << 16;
    out->a[G3D_ATTR_G] = (int32_t)((v->color >> 8) & 0xFFu) << 16;
    out->a[G3D_ATTR_B] = (int32_t)(v->color & 0xFFu) << 16;
    out->u = v->u;
    out->v = v->v;
}

/* Twice the signed area on screen (y down): negative when the corners turn
   counter-clockwise as the viewer sees them, i.e. front-facing */
static int64_t screen_area(const g3d_rvert_t* p, uint32_t n) {
    int64_t a = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const g3d_rvert_t* u = &p[i];
        const g3d_rvert_t* v = &p[(i + 1) % n];
        a += (int64_t)u->x * v->y - (int64_t)v->x * u->y;
    }
    return a;
}

static void draw_triangle(kos_g3d_context_t* ctx, const g3d_raster_target_t* rt,
                          const kos_g3d_vertex_t* a, const kos_g3d_vertex_t* b, const kos_g3d_vertex_t* c) {
    g3d_cvert_t cv[3];
    transform(&ctx->mvp, a, &cv[0]);
    transform(&ctx->mvp, b, &cv[1]);
    transform(&ctx->mvp, c, &cv[2]);
    g3d_rvert_t poly[G3D_MAX_POLY];
    const uint32_t n = g3d_clip_project(&cv[0], &cv[1], &cv[2], rt->width, rt->height, poly);
    if (n < 3) return;
    const int64_t area = screen_area(poly, n);
    if (area == 0) return;
    const uint32_t cull = ctx->cull & G3D_CULL_MASK;
    if (cull == KOS_G3D_CULL_BACK && area > 0) return;
    if (cull == KOS_G3D_CULL_FRONT && area < 0) return;
    if (rt->texture) g3d_prepare_texture(poly, n, rt->texture);
    for (uint32_t i = 1; i + 1 < n; ++i) {
        ctx->stats_pixels += g3d_raster_triangle(rt, &poly[0], &poly[i], &poly[i + 1]);
        ++ctx->stats_triangles;
    }
}

static int initialised(const kos_g3d_context_t* ctx) { return ctx && ctx->magic == G3D_MAGIC; }

/* A validated draw call, on the device: 1 if it went there (*rc is set) */
static int on_device(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t vertex_count,
                     const uint16_t* indices, uint32_t index_count, int32_t* rc) {
    if (ctx->backend != KOS_G3D_BACKEND_DEVICE) return 0;
    const g3d_device_t* dev = (const g3d_device_t*)ctx->device;
    if (!dev) {                                     /* hardware mode, lost earlier */
        *rc = KOS_GFX_E_DEVICE_LOST;
        return 1;
    }
    update_mvp(ctx);
    g3d_device_draw_t d;
    d.mvp = &ctx->mvp;
    d.cull = ctx->cull;
    d.texture = ctx->texture;
    d.vertices = v;
    d.vertex_count = vertex_count;
    d.indices = indices;
    d.index_count = index_count;
    *rc = g3d_device_result(ctx, dev->draw(ctx->device_handle, &d));
    return 1;
}

static void raster_target(const kos_g3d_context_t* ctx, g3d_raster_target_t* rt) {
    rt->pixels = ctx->target.pixels;
    rt->width = ctx->target.width;
    rt->height = ctx->target.height;
    rt->stride = ctx->target.stride;
    rt->depth = ctx->depth;
    rt->texture = ctx->texture;
    rt->modulate = (ctx->cull & G3D_STATE_MODULATE) != 0;
}

int32_t kos_g3d_draw_triangles(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t count) {
    if (!initialised(ctx) || count % 3u || count > KOS_G3D_MAX_VERTICES || (count && !v))
        return KOS_GFX_E_INVALID;
    int32_t rc;
    if (on_device(ctx, v, count, 0, 0, &rc)) return rc;
    update_mvp(ctx);
    g3d_raster_target_t rt;
    raster_target(ctx, &rt);
    for (uint32_t i = 0; i < count; i += 3) draw_triangle(ctx, &rt, &v[i], &v[i + 1], &v[i + 2]);
    return KOS_GFX_OK;
}

int32_t kos_g3d_draw_indexed(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t vertex_count,
                             const uint16_t* indices, uint32_t index_count) {
    if (!initialised(ctx) || index_count % 3u || index_count > KOS_G3D_MAX_VERTICES ||
        vertex_count > KOS_G3D_MAX_VERTICES || (index_count && (!v || !indices)))
        return KOS_GFX_E_INVALID;
    for (uint32_t i = 0; i < index_count; ++i)    /* all checked first: a bad call draws nothing */
        if (indices[i] >= vertex_count) return KOS_GFX_E_INVALID;
    int32_t rc;
    if (on_device(ctx, v, vertex_count, indices, index_count, &rc)) return rc;
    update_mvp(ctx);
    g3d_raster_target_t rt;
    raster_target(ctx, &rt);
    for (uint32_t i = 0; i < index_count; i += 3)
        draw_triangle(ctx, &rt, &v[indices[i]], &v[indices[i + 1]], &v[indices[i + 2]]);
    return KOS_GFX_OK;
}
