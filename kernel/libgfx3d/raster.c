/* Triangle rasterizer of libgfx3d (see g3d_internal.h).
 *
 * Edge functions on 24.8 positions, evaluated in 64-bit integers at pixel
 * centres and stepped one pixel at a time. A pixel is covered when its
 * centre is inside all three edges; a centre exactly on an edge counts only
 * for top and left edges (top-left rule), so two triangles sharing an edge
 * cover every pixel along it exactly once. Attributes are planes over the
 * screen, their gradients computed once per triangle.
 *
 * The loops only visit the triangle's bounding box clipped to the target,
 * so nothing is ever written outside it, whatever the coordinates. */

#include "g3d_internal.h"

/* Exact 64-bit division, rounded towards zero like C's. Programs have no
   libgcc, so on i386 it is built from 32-bit divisions: with a divisor that
   fits 32 bits (nearly always) two divl give the quotient; a larger divisor
   leaves a quotient under 2^32, found bit by bit. */
#if defined(__kcc__)
/* kcc divides long longs with a routine of its own that takes the same two
   divl for a 32-bit divisor, and gives 0 for a zero one */
int64_t g3d_div64(int64_t n, int64_t d) { return d ? n / d : 0; }
#else
int64_t g3d_div64(int64_t n, int64_t d) {
    const int neg = (n < 0) != (d < 0);
    const uint64_t un = n < 0 ? (uint64_t)0 - (uint64_t)n : (uint64_t)n;
    const uint64_t ud = d < 0 ? (uint64_t)0 - (uint64_t)d : (uint64_t)d;
    uint64_t q;
    if (ud == 0) return 0;
#if defined(__i386__)
    if ((ud >> 32) == 0) {
        const uint32_t d32 = (uint32_t)ud, hi = (uint32_t)(un >> 32), lo = (uint32_t)un;
        uint32_t rem = hi % d32, qlo;
        /* (rem:lo) / d32 fits 32 bits because rem < d32 */
#if defined(__kcc__)
        qlo = __builtin_udiv64_32((uint64_t)rem << 32 | lo, d32);
#else
        __asm__("divl %4" : "=a"(qlo), "=d"(rem) : "a"(lo), "d"(rem), "rm"(d32));
#endif
        q = (uint64_t)(hi / d32) << 32 | qlo;
    } else {
        uint64_t r = un;
        q = 0;
        for (int i = 31; i >= 0; --i)
            if ((r >> i) >= ud) { r -= ud << i; q |= (uint64_t)1 << i; }
    }
#else
    q = un / ud;
#endif
    return neg ? -(int64_t)q : (int64_t)q;
}
#endif

/* orient2d(a, b, p): > 0 when p is on the inner side of edge a -> b for the
   winding the rasterizer normalises to. */
static int64_t edge_at(const g3d_rvert_t* a, const g3d_rvert_t* b, int64_t px, int64_t py) {
    return ((int64_t)b->x - a->x) * (py - a->y) - ((int64_t)b->y - a->y) * (px - a->x);
}

/* Top-left rule for edge a -> b (y grows downwards, triangle normalised so
   that orient2d(v0, v1, v2) > 0): a top edge is horizontal going right, a
   left edge goes up. */
static int is_top_left(const g3d_rvert_t* a, const g3d_rvert_t* b) {
    const int32_t dx = b->x - a->x, dy = b->y - a->y;
    return (dy == 0 && dx > 0) || dy < 0;
}

static inline int32_t floor_div_sub(int32_t v) { return v >> G3D_SUB_BITS; }   /* floor(v / 256) */

/* 16.16 colour channel to 0..255, for the 32-bit steps along a span */
static inline uint32_t channel32(int32_t v) {
    v = (v + 0x8000) >> 16;
    return v < 0 ? 0u : (v > 255 ? 255u : (uint32_t)v);
}

/* round(t * c / 255) for t, c in 0..255, without a division: exact */
static inline uint32_t tint8(uint32_t t, uint32_t c) {
    const uint32_t x = t * c + 128u;
    return (x + (x >> 8)) >> 8;
}

/* Whether a channel's 16.16 value v, and v + n * d, both round to 0..255
   (v and d clamped: the sum cannot overflow 32 bits for n < 16) */
static inline int in_channel(int32_t v, int32_t d, int32_t n) {
    const int32_t top = (255 << 16) + 0x7FFF, end = v + n * d;
    return v >= -0x8000 && v <= top && end >= -0x8000 && end <= top;
}

/* A colour plane's value and step for 32-bit sums over one segment (at
   most G3D_SPAN pixels): inside a triangle the values stay within 0..255
   (16.16); clamping keeps the sums of a sliver's huge gradients in range */
static inline int32_t clamp_value(int64_t v) {
    return v < -((int64_t)1 << 30) ? -(1 << 30) : (v > ((int64_t)1 << 30) ? (1 << 30) : (int32_t)v);
}
static inline int32_t clamp_step(int64_t v) {
    return v < -((int64_t)1 << 26) ? -(1 << 26) : (v > ((int64_t)1 << 26) ? (1 << 26) : (int32_t)v);
}

static inline uint32_t channel(int64_t v) {
    v = (v + 0x8000) >> 16;                       /* 16.16 -> integer, rounded */
    return v < 0 ? 0u : (v > 255 ? 255u : (uint32_t)v);
}

/* A plane over the screen through three corner values c0..c2 (any int64 up
   to 2^46): value at the first pixel centre (dx, dy from corner 0, 24.8)
   and steps per pixel. The differences are scaled down to 2^34 before the
   products so they stay in 64 bits; the gradients are capped at 2^42. */
typedef struct { int64_t start, gx, gy; } plane_t;

static plane_t make_plane(int64_t c0, int64_t c1, int64_t c2, int64_t x10, int64_t y10, int64_t x20,
                          int64_t y20, int64_t area, int64_t dx, int64_t dy) {
    int64_t d1 = c1 - c0, d2 = c2 - c0;
    const int64_t m1 = d1 < 0 ? -d1 : d1, m2 = d2 < 0 ? -d2 : d2;
    int s = 0;
    while (((m1 > m2 ? m1 : m2) >> s) >= ((int64_t)1 << 34)) ++s;
    d1 >>= s;                                     /* arithmetic shift: no 64-bit division */
    d2 >>= s;
    plane_t p;
    p.gx = g3d_div64((d1 * y20 - d2 * y10) * G3D_SUB_ONE, area);
    p.gy = g3d_div64((d2 * x10 - d1 * x20) * G3D_SUB_ONE, area);
    const int64_t cap = ((int64_t)1 << 42) >> s;
    if (p.gx > cap) p.gx = cap;
    if (p.gx < -cap) p.gx = -cap;
    if (p.gy > cap) p.gy = cap;
    if (p.gy < -cap) p.gy = -cap;
    p.gx *= (int64_t)1 << s;
    p.gy *= (int64_t)1 << s;
    p.start = c0 + ((p.gx * dx + p.gy * dy) >> G3D_SUB_BITS);
    return p;
}

/* Texel coordinate from u * q and q: (uq << 16) / q in texel units 16.16,
   saturated where rounding pushed the plane outside its range */
static inline uint32_t tex_coord(int64_t uq, int64_t q) {
    if (q < 1) q = 1;
    if (q > ((int64_t)1 << G3D_Q_BITS)) q = (int64_t)1 << G3D_Q_BITS;
    if (uq < 0) return 0;
    if ((uq >> 16) >= q) return 0xFFFFFFFFu;               /* quotient would not fit */
    return g3d_udiv64_32((uint64_t)uq << 16, (uint32_t)q);
}

/* The pixels of a row inside all three edges, as offsets lo..hi from the
   row's first pixel (n pixels in the bounding box): where every edge
   function, e + i * s, is >= 0. Worked out with a division per edge that
   crosses the row instead of testing each pixel; exactly the pixels the
   test would take. Returns 0 when there are none. */
static int row_span(const int64_t e[3], const int64_t s[3], int32_t n, int32_t* lo, int32_t* hi) {
    int32_t a = 0, b = n - 1;
    for (int k = 0; k < 3; ++k) {
        const int64_t first = e[k], last = e[k] + s[k] * (n - 1);
        if (first >= 0 && last >= 0) continue;    /* inside along the whole row */
        if (first < 0 && last < 0) return 0;      /* outside along the whole row */
        if (s[k] > 0) {                           /* enters at ceil(-first / s) */
            const int32_t i = (int32_t)g3d_div64(-first + s[k] - 1, s[k]);
            if (i > a) a = i;
        } else {                                  /* leaves after floor(first / -s) */
            const int32_t i = (int32_t)g3d_div64(first, -s[k]);
            if (i < b) b = i;
        }
    }
    if (a > b) return 0;
    *lo = a;
    *hi = b;
    return 1;
}

/* Perspective correction is exact at the ends of segments of at most
   G3D_SPAN pixels and linear in between, as long as that moves the texture
   by less than 2^-G3D_SPAN_ERR_SHIFT of a pixel; otherwise the segment is
   halved.

   Along a segment of n pixels, u = (u q) / q is a hyperbola, and the largest
   gap between it and the line through its ends is
   |u1 - u0| (sqrt q1 - sqrt q0)^2 / |q1 - q0|, at most
   |u1 - u0| |q1 - q0| / (4 min(q0, q1)) texels. The texture moves by
   |u1 - u0| / n texels per pixel, so in pixels the gap is at most
   n |q1 - q0| / (4 min(q0, q1)), whatever the texture's size or scale: the
   same bound for u and v. (Measured with the segment's mean texels per
   pixel, so "about".) A wall facing the camera, q constant, takes whole
   segments; a floor at a grazing angle, shorter ones. */
#define G3D_SPAN     16

static inline int32_t texel_coord(int64_t uq, int64_t q) {
    const uint32_t c = tex_coord(uq, q);
    return c > 0x7FFFFFFFu ? 0x7FFFFFFF : (int32_t)c;
}

static inline int segment_close(int64_t q0, int64_t q1, int32_t n) {
    if (q0 < 1) q0 = 1;
    if (q1 < 1) q1 = 1;
    const int64_t dq = q1 > q0 ? q1 - q0 : q0 - q1;
    /* dq < 2^25, n <= 16: the product fits */
    return ((dq * n) << G3D_SPAN_ERR_SHIFT) <= 4 * (q0 < q1 ? q0 : q1);
}

uint32_t g3d_raster_triangle(const g3d_raster_target_t* t,
                             const g3d_rvert_t* v0, const g3d_rvert_t* v1, const g3d_rvert_t* v2) {
    if (!t || !t->pixels || !t->width || !t->height) return 0;

    int64_t area = edge_at(v0, v1, v2->x, v2->y);
    if (area == 0) return 0;                      /* degenerate: draws nothing */
    if (area < 0) {                               /* normalise the winding */
        const g3d_rvert_t* tmp = v1; v1 = v2; v2 = tmp;
        area = -area;
    }

    /* Pixels whose centres (p * 256 + 128) fall inside the bounding box */
    int32_t minx = v0->x, maxx = v0->x, miny = v0->y, maxy = v0->y;
    const g3d_rvert_t* corner[2] = { v1, v2 };
    for (int k = 0; k < 2; ++k) {
        if (corner[k]->x < minx) minx = corner[k]->x;
        if (corner[k]->x > maxx) maxx = corner[k]->x;
        if (corner[k]->y < miny) miny = corner[k]->y;
        if (corner[k]->y > maxy) maxy = corner[k]->y;
    }
    int32_t px0 = -floor_div_sub(-(minx - G3D_SUB_HALF));      /* ceil */
    int32_t py0 = -floor_div_sub(-(miny - G3D_SUB_HALF));
    int32_t px1 = floor_div_sub(maxx - G3D_SUB_HALF);
    int32_t py1 = floor_div_sub(maxy - G3D_SUB_HALF);
    if (px0 < 0) px0 = 0;
    if (py0 < 0) py0 = 0;
    if (px1 > (int32_t)t->width - 1) px1 = (int32_t)t->width - 1;
    if (py1 > (int32_t)t->height - 1) py1 = (int32_t)t->height - 1;
    if (px0 > px1 || py0 > py1) return 0;         /* outside the target */

    /* Edge functions at the first pixel centre, and their steps per pixel */
    const g3d_rvert_t* ea[3] = { v1, v2, v0 };
    const g3d_rvert_t* eb[3] = { v2, v0, v1 };
    const int64_t cx = (int64_t)px0 * G3D_SUB_ONE + G3D_SUB_HALF;
    const int64_t cy = (int64_t)py0 * G3D_SUB_ONE + G3D_SUB_HALF;
    int64_t row_e[3], step_x[3], step_y[3];
    for (int k = 0; k < 3; ++k) {
        row_e[k] = edge_at(ea[k], eb[k], cx, cy) - (is_top_left(ea[k], eb[k]) ? 0 : 1);
        step_x[k] = -((int64_t)eb[k]->y - ea[k]->y) * G3D_SUB_ONE;
        step_y[k] = ((int64_t)eb[k]->x - ea[k]->x) * G3D_SUB_ONE;
    }

    /* Attribute planes: value at the first pixel centre and steps per pixel */
    int64_t row_a[G3D_NATTR], ax[G3D_NATTR], ay[G3D_NATTR];
    const int64_t x10 = (int64_t)v1->x - v0->x, y10 = (int64_t)v1->y - v0->y;
    const int64_t x20 = (int64_t)v2->x - v0->x, y20 = (int64_t)v2->y - v0->y;
    /* A textured triangle takes its colours from the texture: no planes,
       unless they tint it */
    const kos_g3d_texture_t* tex = t->texture;
    for (int k = 0; k < G3D_NATTR; ++k) {
        if (tex && !t->modulate) { row_a[k] = ax[k] = ay[k] = 0; continue; }
        const int64_t d1 = (int64_t)v1->a[k] - v0->a[k], d2 = (int64_t)v2->a[k] - v0->a[k];
        ax[k] = g3d_div64((d1 * y20 - d2 * y10) * G3D_SUB_ONE, area);
        ay[k] = g3d_div64((d2 * x10 - d1 * x20) * G3D_SUB_ONE, area);
        /* A sliver can have a huge gradient; past 2^31 per pixel it means
           nothing for 16.16 values, and capping keeps the products below in
           64 bits wherever the corners are. */
        if (ax[k] > 0x7FFFFFFF) ax[k] = 0x7FFFFFFF;
        if (ax[k] < -0x7FFFFFFF) ax[k] = -0x7FFFFFFF;
        if (ay[k] > 0x7FFFFFFF) ay[k] = 0x7FFFFFFF;
        if (ay[k] < -0x7FFFFFFF) ay[k] = -0x7FFFFFFF;
        row_a[k] = v0->a[k] + ((ax[k] * (cx - v0->x) + ay[k] * (cy - v0->y)) >> G3D_SUB_BITS);
    }

    /* Depth plane, in units of 2^-G3D_DEPTH_FRAC. Corners are at most 2^28
       and positions 2^19, so the numerators stay under 2^62; gradients are
       capped at 2^40 (meaningless beyond) to keep the products in 64 bits. */
    int64_t row_z = 0, zx = 0, zy = 0;
    if (t->depth) {
        const int64_t d1 = (int64_t)v1->z - v0->z, d2 = (int64_t)v2->z - v0->z;
        zx = g3d_div64((d1 * y20 - d2 * y10) * (G3D_SUB_ONE << G3D_DEPTH_FRAC), area);
        zy = g3d_div64((d2 * x10 - d1 * x20) * (G3D_SUB_ONE << G3D_DEPTH_FRAC), area);
        const int64_t cap = (int64_t)1 << 40;
        if (zx > cap) zx = cap;
        if (zx < -cap) zx = -cap;
        if (zy > cap) zy = cap;
        if (zy < -cap) zy = -cap;
        row_z = (int64_t)v0->z * (1 << G3D_DEPTH_FRAC) + ((zx * (cx - v0->x) + zy * (cy - v0->y)) >> G3D_SUB_BITS);
    }

    /* Texture planes: q, tu * q and tv * q are linear on screen */
    plane_t pq = { 0, 0, 0 }, pu = { 0, 0, 0 }, pv = { 0, 0, 0 };
    uint32_t umask = 0, vmask = 0;
    if (tex) {
        const int64_t dx = cx - v0->x, dy = cy - v0->y;
        pq = make_plane(v0->q, v1->q, v2->q, x10, y10, x20, y20, area, dx, dy);
        pu = make_plane(((int64_t)v0->tu * v0->q) >> 16, ((int64_t)v1->tu * v1->q) >> 16,
                        ((int64_t)v2->tu * v2->q) >> 16, x10, y10, x20, y20, area, dx, dy);
        pv = make_plane(((int64_t)v0->tv * v0->q) >> 16, ((int64_t)v1->tv * v1->q) >> 16,
                        ((int64_t)v2->tv * v2->q) >> 16, x10, y10, x20, y20, area, dx, dy);
        umask = tex->width - 1u;
        vmask = tex->height - 1u;
    }

    const int32_t nx = px1 - px0 + 1;
    uint32_t written = 0;
    uint8_t* row = (uint8_t*)t->pixels + (uint32_t)py0 * t->stride;
    uint32_t* zrow = t->depth ? t->depth + (uint32_t)py0 * t->width : (uint32_t*)0;
    for (int32_t py = py0; py <= py1; ++py, row += t->stride) {
        int32_t lo, hi;
        if (row_span(row_e, step_x, nx, &lo, &hi)) {
            uint32_t* out = (uint32_t*)row;
            const int64_t off = lo;
            int64_t z = row_z + off * zx;
            if (tex) {
                int64_t q = pq.start + off * pq.gx, uq = pu.start + off * pu.gx, vq = pv.start + off * pv.gx;
                int32_t u = texel_coord(uq, q), v = texel_coord(vq, q);
                int32_t x = px0 + lo;
                const int32_t xend = px0 + hi;
                /* Tint: the colour at the segment's start (exact) */
                int64_t tr = 0, tg = 0, tb = 0;
                if (t->modulate) {
                    tr = row_a[G3D_ATTR_R] + off * ax[G3D_ATTR_R];
                    tg = row_a[G3D_ATTR_G] + off * ax[G3D_ATTR_G];
                    tb = row_a[G3D_ATTR_B] + off * ax[G3D_ATTR_B];
                }
                for (;;) {
                    /* A segment from x to x + n (n pixels, the next one's
                       start exact), as long as the linear texel coordinates
                       stay close to the exact ones (segment_close) */
                    int32_t n = xend - x;
                    if (n > G3D_SPAN) n = G3D_SPAN;
                    int32_t u1 = u, v1 = v;
                    int64_t q1 = q, uq1 = uq, vq1 = vq;
                    while (n > 0) {
                        q1 = q + n * pq.gx;
                        uq1 = uq + n * pu.gx;
                        vq1 = vq + n * pv.gx;
                        u1 = texel_coord(uq1, q1);
                        v1 = texel_coord(vq1, q1);
                        if (n == 1 || segment_close(q, q1, n)) break;
                        n >>= 1;
                    }
                    const int32_t count = n > 0 ? n : 1;   /* the last pixel alone */
                    const int32_t du = n > 0 ? (u1 - u) / n : 0, dv = n > 0 ? (v1 - v) / n : 0;
                    int32_t cu = u, cv = v;
                    if (!t->modulate) {
                        for (int32_t i = 0; i < count; ++i, ++x, cu += du, cv += dv, z += zx) {
                            if (zrow) {
                                int64_t zi = z >> G3D_DEPTH_FRAC;
                                if (zi < 0) zi = 0;
                                if (zi > (int64_t)G3D_DEPTH_ONE) zi = G3D_DEPTH_ONE;
                                if ((uint32_t)zi >= zrow[x]) continue;      /* not strictly nearer */
                                zrow[x] = (uint32_t)zi;
                            }
                            const uint32_t tx = ((uint32_t)cu >> 16) & umask, ty = ((uint32_t)cv >> 16) & vmask;
                            out[x] = *(const uint32_t*)((const uint8_t*)tex->pixels + ty * tex->stride + tx * 4u) & 0x00FFFFFFu;
                            ++written;
                        }
                    } else {
                        int32_t cr = clamp_value(tr), cg = clamp_value(tg), cb = clamp_value(tb);
                        const int32_t dr = clamp_step(ax[G3D_ATTR_R]), dg = clamp_step(ax[G3D_ATTR_G]),
                                      db = clamp_step(ax[G3D_ATTR_B]);
                        /* Colours are linear along the segment: when both of
                           its ends round to 0..255, so does every pixel, and
                           channel32 needs no clamps (the rounding is added
                           once, here) */
                        const int32_t last = count - 1;
                        if (in_channel(cr, dr, last) && in_channel(cg, dg, last) && in_channel(cb, db, last)) {
                            cr += 0x8000; cg += 0x8000; cb += 0x8000;
                            for (int32_t i = 0; i < count; ++i, ++x, cu += du, cv += dv, z += zx, cr += dr, cg += dg, cb += db) {
                                if (zrow) {
                                    int64_t zi = z >> G3D_DEPTH_FRAC;
                                    if (zi < 0) zi = 0;
                                    if (zi > (int64_t)G3D_DEPTH_ONE) zi = G3D_DEPTH_ONE;
                                    if ((uint32_t)zi >= zrow[x]) continue;
                                    zrow[x] = (uint32_t)zi;
                                }
                                const uint32_t tx = ((uint32_t)cu >> 16) & umask, ty = ((uint32_t)cv >> 16) & vmask;
                                const uint32_t c = *(const uint32_t*)((const uint8_t*)tex->pixels + ty * tex->stride + tx * 4u);
                                out[x] = tint8((c >> 16) & 0xFFu, (uint32_t)cr >> 16) << 16 |
                                         tint8((c >> 8) & 0xFFu, (uint32_t)cg >> 16) << 8 | tint8(c & 0xFFu, (uint32_t)cb >> 16);
                                ++written;
                            }
                        } else {
                            for (int32_t i = 0; i < count; ++i, ++x, cu += du, cv += dv, z += zx, cr += dr, cg += dg, cb += db) {
                                if (zrow) {
                                    int64_t zi = z >> G3D_DEPTH_FRAC;
                                    if (zi < 0) zi = 0;
                                    if (zi > (int64_t)G3D_DEPTH_ONE) zi = G3D_DEPTH_ONE;
                                    if ((uint32_t)zi >= zrow[x]) continue;
                                    zrow[x] = (uint32_t)zi;
                                }
                                const uint32_t tx = ((uint32_t)cu >> 16) & umask, ty = ((uint32_t)cv >> 16) & vmask;
                                const uint32_t c = *(const uint32_t*)((const uint8_t*)tex->pixels + ty * tex->stride + tx * 4u);
                                out[x] = tint8((c >> 16) & 0xFFu, channel32(cr)) << 16 |
                                         tint8((c >> 8) & 0xFFu, channel32(cg)) << 8 | tint8(c & 0xFFu, channel32(cb));
                                ++written;
                            }
                        }
                        tr += (int64_t)count * ax[G3D_ATTR_R];
                        tg += (int64_t)count * ax[G3D_ATTR_G];
                        tb += (int64_t)count * ax[G3D_ATTR_B];
                    }
                    if (n == 0) break;
                    u = u1; v = v1; q = q1; uq = uq1; vq = vq1;
                }
            } else {
                int64_t r = row_a[G3D_ATTR_R] + off * ax[G3D_ATTR_R];
                int64_t g = row_a[G3D_ATTR_G] + off * ax[G3D_ATTR_G];
                int64_t b = row_a[G3D_ATTR_B] + off * ax[G3D_ATTR_B];
                for (int32_t x = px0 + lo; x <= px0 + hi; ++x) {
                    int write = 1;
                    if (zrow) {
                        int64_t zi = z >> G3D_DEPTH_FRAC;
                        if (zi < 0) zi = 0;
                        if (zi > (int64_t)G3D_DEPTH_ONE) zi = G3D_DEPTH_ONE;
                        if ((uint32_t)zi < zrow[x]) zrow[x] = (uint32_t)zi;   /* strictly nearer */
                        else write = 0;
                    }
                    if (write) {
                        out[x] = (channel(r) << 16) | (channel(g) << 8) | channel(b);
                        ++written;
                    }
                    r += ax[G3D_ATTR_R]; g += ax[G3D_ATTR_G]; b += ax[G3D_ATTR_B];
                    z += zx;
                }
            }
        }
        for (int k = 0; k < 3; ++k) row_e[k] += step_y[k];
        for (int k = 0; k < G3D_NATTR; ++k) row_a[k] += ay[k];
        row_z += zy;
        pq.start += pq.gy; pu.start += pu.gy; pv.start += pv.gy;
        if (zrow) zrow += t->width;
    }
    return written;
}
