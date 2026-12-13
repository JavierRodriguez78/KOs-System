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

int64_t g3d_div64(int64_t n, int64_t d) {
    const int neg = (n < 0) != (d < 0);
    uint64_t un = n < 0 ? (uint64_t)0 - (uint64_t)n : (uint64_t)n;
    uint64_t ud = d < 0 ? (uint64_t)0 - (uint64_t)d : (uint64_t)d;
    uint64_t q = 0, r = 0;
    if (ud == 0) return 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((un >> i) & 1u);
        if (r >= ud) { r -= ud; q |= (uint64_t)1 << i; }
    }
    return neg ? -(int64_t)q : (int64_t)q;
}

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
    for (int k = 0; k < G3D_NATTR; ++k) {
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
    const kos_g3d_texture_t* tex = t->texture;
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

    uint32_t written = 0;
    uint8_t* row = (uint8_t*)t->pixels + (uint32_t)py0 * t->stride;
    uint32_t* zrow = t->depth ? t->depth + (uint32_t)py0 * t->width : (uint32_t*)0;
    for (int32_t py = py0; py <= py1; ++py, row += t->stride) {
        int64_t e0 = row_e[0], e1 = row_e[1], e2 = row_e[2];
        int64_t r = row_a[G3D_ATTR_R], g = row_a[G3D_ATTR_G], b = row_a[G3D_ATTR_B];
        int64_t z = row_z;
        int64_t q = pq.start, uq = pu.start, vq = pv.start;
        uint32_t* out = (uint32_t*)row;
        for (int32_t px = px0; px <= px1; ++px) {
            if ((e0 | e1 | e2) >= 0) {            /* all three non-negative */
                int write = 1;
                if (zrow) {
                    int64_t zi = z >> G3D_DEPTH_FRAC;
                    if (zi < 0) zi = 0;
                    if (zi > (int64_t)G3D_DEPTH_ONE) zi = G3D_DEPTH_ONE;
                    if ((uint32_t)zi < zrow[px]) zrow[px] = (uint32_t)zi;   /* strictly nearer */
                    else write = 0;
                }
                if (write) {
                    if (tex) {
                        const uint32_t tx = (tex_coord(uq, q) >> 16) & umask;
                        const uint32_t ty = (tex_coord(vq, q) >> 16) & vmask;
                        out[px] = *(const uint32_t*)((const uint8_t*)tex->pixels + ty * tex->stride + tx * 4u) & 0x00FFFFFFu;
                    } else {
                        out[px] = (channel(r) << 16) | (channel(g) << 8) | channel(b);
                    }
                    ++written;
                }
            }
            e0 += step_x[0]; e1 += step_x[1]; e2 += step_x[2];
            r += ax[G3D_ATTR_R]; g += ax[G3D_ATTR_G]; b += ax[G3D_ATTR_B];
            z += zx;
            q += pq.gx; uq += pu.gx; vq += pv.gx;
        }
        for (int k = 0; k < 3; ++k) row_e[k] += step_y[k];
        for (int k = 0; k < G3D_NATTR; ++k) row_a[k] += ay[k];
        row_z += zy;
        pq.start += pq.gy; pu.start += pu.gy; pv.start += pv.gy;
        if (zrow) zrow += t->width;
    }
    return written;
}
