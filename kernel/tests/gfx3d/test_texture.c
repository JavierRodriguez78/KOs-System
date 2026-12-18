/* Tests of libgfx3d texturing (nearest texel, perspective-correct, repeat),
 * run on the build machine like the other gfx3d tests.
 *
 * Exact cases map texels onto whole pixel blocks of a square facing the
 * camera. Tilted faces are compared with a reference in doubles: the ray
 * through each pixel centre hits the triangle's plane in view space, the
 * barycentric weights of that point give (u, v), and the texel follows.
 * A pixel may differ only when the exact coordinate is within rounding, or
 * 2^-G3D_SPAN_ERR_SHIFT of a pixel along the row (1/8: the most the
 * rasterizer's linear stretches move the texture), of a texel boundary.
 *
 * Set G3D_TEST_PPM=dir to also write the images as .ppm files. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g3d_internal.h"

static int g_pass, g_fail;

#define CHECK(name, cond) do { if (cond) { ++g_pass; printf("PASS %s\n", name); } \
                               else { ++g_fail; printf("FAIL %s (%s:%d)\n", name, __FILE__, __LINE__); } } while (0)

#define FX(d) ((kos_fx)lround((d) * 65536.0))
static double D(kos_fx v) { return v / 65536.0; }

#define MAXW 96
#define MAXH 72
#define BG 0x00102030u

typedef struct {
    uint32_t color[MAXW * MAXH];
    uint32_t depth[MAXW * MAXH];
    kos_g3d_target_t t;
    kos_g3d_context_t ctx;
} Scene;

/* w x h target with depth, fov 90 degrees, near 0.5, far 100, camera at the
   origin looking down -Z, no culling */
static void scene_init(Scene* s, uint32_t w, uint32_t h) {
    s->t.pixels = s->color;
    s->t.width = w;
    s->t.height = h;
    s->t.stride = w * 4;
    if (kos_g3d_init(&s->ctx, &s->t, s->depth, w * h * 4) != KOS_GFX_OK) { printf("init failed\n"); exit(2); }
    kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR, BG);
    kos_g3d_mat4_t p;
    kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(90), (kos_fx)(((int64_t)w << 16) / h), KOS_FX(0.5), KOS_FX_INT(100));
    kos_g3d_set_projection(&s->ctx, &p);
    kos_g3d_set_cull(&s->ctx, KOS_G3D_CULL_NONE);
}

static uint32_t px(const Scene* s, uint32_t x, uint32_t y) { return s->color[y * s->t.width + x]; }

static kos_g3d_vertex_t VT(double x, double y, double z, double u, double v) {
    kos_g3d_vertex_t r = { FX(x), FX(y), FX(z), FX(u), FX(v), 0xFF00FF };   /* colour must be ignored */
    return r;
}

static void save_ppm(const Scene* s, const char* name) {
    const char* dir = getenv("G3D_TEST_PPM");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", s->t.width, s->t.height);
    for (uint32_t i = 0; i < s->t.width * s->t.height; ++i) {
        const uint32_t c = s->color[i];
        fputc((int)((c >> 16) & 255), f); fputc((int)((c >> 8) & 255), f); fputc((int)(c & 255), f);
    }
    fclose(f);
}

/* ------------------------------------------------------------------ textures */

/* Every texel a different colour that encodes its position: 0x00XXYY..
   (top byte set to check it is dropped). Rows padded by 3 texels. */
#define TPAD 3
static uint32_t g_texels[1024 * 2 + 64 * (64 + TPAD)];

static kos_g3d_texture_t make_texture(uint32_t w, uint32_t h) {
    const uint32_t pitch = w + TPAD;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < pitch; ++x)
            g_texels[y * pitch + x] = x < w ? (0xAA000000u | (x << 12) | (y << 2) | 1u) : 0x00FF00FFu;
    kos_g3d_texture_t t = { g_texels, w, h, pitch * 4 };
    return t;
}

static uint32_t texel(uint32_t x, uint32_t y) { return ((x << 12) | (y << 2) | 1u); }

/* Square of half-size 1 facing the camera at depth z, uv from (u0, v0) at
   its top-left corner to (u1, v1) at the bottom-right */
static void square(kos_g3d_vertex_t* q, double z, double u0, double v0, double u1, double v1) {
    q[0] = VT(-1, -1, z, u0, v1); q[1] = VT(1, -1, z, u1, v1); q[2] = VT(1, 1, z, u1, v0);
    q[3] = VT(-1, -1, z, u0, v1); q[4] = VT(1, 1, z, u1, v0); q[5] = VT(-1, 1, z, u0, v0);
}

/* The square at depth 2 covers pixels 16..47 of a 64x64 target. Pixel
   (16 + i, 16 + j) must show texel (fu(i), fv(j)). */
static int square_maps(const Scene* s, uint32_t tw, uint32_t th, double u0, double v0, double u1, double v1) {
    int bad = 0;
    for (int j = 0; j < 32; ++j)
        for (int i = 0; i < 32; ++i) {
            const double u = u0 + (u1 - u0) * (i + 0.5) / 32, v = v0 + (v1 - v0) * (j + 0.5) / 32;
            const uint32_t tx = (uint32_t)((int64_t)floor(u * tw) & (tw - 1));
            const uint32_t ty = (uint32_t)((int64_t)floor(v * th) & (th - 1));
            if (px(s, 16 + (uint32_t)i, 16 + (uint32_t)j) != texel(tx, ty)) {
                if (bad < 3) printf("     pixel (%d,%d) = %06x, want texel (%u,%u) = %06x\n", 16 + i, 16 + j,
                                    px(s, 16 + (uint32_t)i, 16 + (uint32_t)j), tx, ty, texel(tx, ty));
                ++bad;
            }
        }
    for (uint32_t y = 0; y < 64; ++y)
        for (uint32_t x = 0; x < 64; ++x)
            if ((x < 16 || x > 47 || y < 16 || y > 47) && px(s, x, y) != BG) ++bad;
    return bad == 0;
}

static int draw_square(Scene* s, const kos_g3d_texture_t* tex, double u0, double v0, double u1, double v1) {
    kos_g3d_vertex_t q[6];
    scene_init(s, 64, 64);
    square(q, -2, u0, v0, u1, v1);
    kos_g3d_set_texture(&s->ctx, tex);
    kos_g3d_draw_triangles(&s->ctx, q, 6);
    return square_maps(s, tex->width, tex->height, u0, v0, u1, v1);
}

static void test_exact(void) {
    static Scene s;
    kos_g3d_texture_t t8 = make_texture(8, 8);
    CHECK("8x8 texture on a 32x32 px square: each texel exactly a 4x4 block, (0,0) top-left",
          draw_square(&s, &t8, 0, 0, 1, 1));
    save_ppm(&s, "tex_square");
    CHECK("vertex colour ignored and texel top byte dropped", px(&s, 16, 16) == texel(0, 0));
    CHECK("uv 0..2 repeats the texture twice each way", draw_square(&s, &t8, 0, 0, 2, 2));
    CHECK("uv -1..0 samples like 0..1 (repeat below zero)", draw_square(&s, &t8, -1, -1, 0, 0));
    CHECK("uv 0.5..1.5: starts mid-texture, wraps at u = 1", draw_square(&s, &t8, 0.5, 0.5, 1.5, 1.5));
    CHECK("uv 1..0: mirrored by the coordinates, not the texture", draw_square(&s, &t8, 1, 1, 0, 0));
    CHECK("uv far from zero (1000..1001, -2000..-1999): same as 0..1",
          draw_square(&s, &t8, 1000, -2000, 1001, -1999));
    kos_g3d_texture_t t41 = make_texture(4, 1);
    CHECK("non-square 4x1 texture", draw_square(&s, &t41, 0, 0, 1, 1));
    kos_g3d_texture_t t11 = make_texture(1, 1);
    CHECK("1x1 texture fills the square with its one texel", draw_square(&s, &t11, 0, 0, 3, 3));
    kos_g3d_texture_t t64 = make_texture(64, 64);
    CHECK("64x64 texture minified on 32x32 px: every other texel", draw_square(&s, &t64, 0, 0, 1, 1));
    kos_g3d_texture_t t1024 = make_texture(1024, 2);
    CHECK("1024x2 texture (the maximum width)", draw_square(&s, &t1024, 0, 0, 1, 1));
}

/* ------------------------------------------------------------------ reference */

typedef struct { int bad, near_boundary, compared, affine_differs; } Cmp;

/* Compare every pixel drawn by one textured triangle with the reference */
static void compare_triangle(Scene* s, const kos_g3d_vertex_t* tri, const kos_g3d_texture_t* tex, Cmp* r, const char* name) {
    kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, BG);
    kos_g3d_draw_triangles(&s->ctx, tri, 3);
    const kos_g3d_context_t* c = &s->ctx;
    double mv[16];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            mv[i * 4 + j] = 0;
            for (int k = 0; k < 4; ++k) mv[i * 4 + j] += D(c->view.m[i * 4 + k]) * D(c->model.m[k * 4 + j]);
        }
    double p[3][3];
    for (int v = 0; v < 3; ++v) {
        const double m[4] = { D(tri[v].x), D(tri[v].y), D(tri[v].z), 1 };
        for (int row = 0; row < 3; ++row)
            p[v][row] = mv[row * 4] * m[0] + mv[row * 4 + 1] * m[1] + mv[row * 4 + 2] * m[2] + mv[row * 4 + 3];
    }
    const double e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
    const double e2[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
    const double n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
    const double nn = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    if (nn == 0) return;
    const uint32_t W = s->t.width, H = s->t.height;
    /* Screen positions of the corners, for the affine (wrong) mapping */
    double sx[3], sy[3];
    for (int v = 0; v < 3; ++v) {
        sx[v] = (p[v][0] * D(c->projection.m[0]) / -p[v][2] + 1) * 0.5 * W;
        sy[v] = (1 - p[v][1] * D(c->projection.m[5]) / -p[v][2]) * 0.5 * H;
    }
    const double sarea = (sx[1] - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (sy[1] - sy[0]);
    for (uint32_t y = 0; y < H; ++y)
        for (uint32_t x = 0; x < W; ++x) {
            const uint32_t got = px(s, x, y);
            if (got == BG) continue;
            /* u, v at the centre, one pixel right, one down, and 1/8 of a
               pixel left and right (how far the rasterizer's linear
               stretches may move the texture along the row, see raster.c) */
            const double shift = 1.0 / (1 << G3D_SPAN_ERR_SHIFT);
            double uv[2][5];
            int ok = 1;
            for (int k = 0; k < 5 && ok; ++k) {
                const double fx = x + 0.5 + (k == 1) - (k == 3) * shift + (k == 4) * shift, fy = y + 0.5 + (k == 2);
                const double dir[3] = { ((fx / W) * 2 - 1) / D(c->projection.m[0]), (1 - (fy / H) * 2) / D(c->projection.m[5]), -1 };
                const double den = n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2];
                if (fabs(den) < 1e-12) { ok = 0; break; }
                const double tt = (n[0] * p[0][0] + n[1] * p[0][1] + n[2] * p[0][2]) / den;
                const double h[3] = { tt * dir[0], tt * dir[1], tt * dir[2] };
                /* Barycentric weights of the hit point in 3D */
                double b[3];
                for (int v = 0; v < 3; ++v) {
                    const double* a = p[(v + 1) % 3];
                    const double* bb = p[(v + 2) % 3];
                    const double ea[3] = { bb[0] - a[0], bb[1] - a[1], bb[2] - a[2] };
                    const double eh[3] = { h[0] - a[0], h[1] - a[1], h[2] - a[2] };
                    const double cr[3] = { ea[1] * eh[2] - ea[2] * eh[1], ea[2] * eh[0] - ea[0] * eh[2], ea[0] * eh[1] - ea[1] * eh[0] };
                    b[v] = (cr[0] * n[0] + cr[1] * n[1] + cr[2] * n[2]) / nn;
                }
                uv[0][k] = b[0] * D(tri[0].u) + b[1] * D(tri[1].u) + b[2] * D(tri[2].u);
                uv[1][k] = b[0] * D(tri[0].v) + b[1] * D(tri[1].v) + b[2] * D(tri[2].v);
            }
            if (!ok) continue;
            ++r->compared;
            const uint32_t size[2] = { tex->width, tex->height };
            uint32_t want_t[2];
            int near = 0;
            for (int a = 0; a < 2; ++a) {
                const double tcoord = uv[a][0] * size[a];
                const double slope = fabs(uv[a][1] - uv[a][0]) * size[a] + fabs(uv[a][2] - uv[a][0]) * size[a];
                const double frac = tcoord - floor(tcoord);
                const double tol = 0.002 + slope / 64;                 /* rounding, texels */
                if (frac < tol || frac > 1 - tol) near = 1;
                /* A texel boundary within 1/8 of a pixel along the row */
                if (floor(uv[a][3] * size[a]) != floor(uv[a][4] * size[a])) near = 1;
                want_t[a] = (uint32_t)((int64_t)floor(tcoord) & (int64_t)(size[a] - 1));
            }
            /* Affine mapping, for the record */
            const double l1 = ((x + 0.5 - sx[0]) * (sy[2] - sy[0]) - (sx[2] - sx[0]) * (y + 0.5 - sy[0])) / sarea;
            const double l2 = ((sx[1] - sx[0]) * (y + 0.5 - sy[0]) - (x + 0.5 - sx[0]) * (sy[1] - sy[0])) / sarea;
            const double au = (1 - l1 - l2) * D(tri[0].u) + l1 * D(tri[1].u) + l2 * D(tri[2].u);
            const double av = (1 - l1 - l2) * D(tri[0].v) + l1 * D(tri[1].v) + l2 * D(tri[2].v);
            const uint32_t atx = (uint32_t)((int64_t)floor(au * size[0]) & (int64_t)(size[0] - 1));
            const uint32_t aty = (uint32_t)((int64_t)floor(av * size[1]) & (int64_t)(size[1] - 1));
            if (texel(atx, aty) != texel(want_t[0], want_t[1])) ++r->affine_differs;
            if (got == texel(want_t[0], want_t[1])) continue;
            if (near) { ++r->near_boundary; continue; }
            if (r->bad < 3) printf("     %s: pixel (%u,%u) = %06x, want texel (%u,%u), u %.4f v %.4f\n", name, x, y, got,
                                   want_t[0], want_t[1], uv[0][0], uv[1][0]);
            ++r->bad;
        }
}

static uint32_t g_rng = 4242;
static double RND(double lo, double hi) {
    g_rng = g_rng * 1103515245u + 12345u;
    return lo + (hi - lo) * ((g_rng >> 8) & 0xFFFF) / 65535.0;
}

static void set_camera(Scene* s, double ex, double ey, double ez, double tx, double ty, double tz) {
    kos_g3d_vec3_t eye = { FX(ex), FX(ey), FX(ez) }, at = { FX(tx), FX(ty), FX(tz) }, up = { 0, KOS_FX_ONE, 0 };
    kos_g3d_mat4_t v;
    kos_g3d_mat4_look_at(&v, &eye, &at, &up);
    kos_g3d_set_view(&s->ctx, &v);
}

static void test_perspective(void) {
    static Scene s;
    kos_g3d_texture_t checker = make_texture(8, 8);
    Cmp r = { 0, 0, 0, 0 };

    /* A face turned 60 degrees: the checkerboard recedes */
    kos_g3d_vertex_t face[6];
    square(face, 0, 0, 0, 1, 1);
    scene_init(&s, 96, 72);
    set_camera(&s, 0, 0, 2.6, 0, 0, 0);
    kos_g3d_mat4_t m;
    kos_g3d_mat4_rotate_y(&m, KOS_G3D_DEG(60));
    kos_g3d_set_model(&s.ctx, &m);
    kos_g3d_set_texture(&s.ctx, &checker);
    compare_triangle(&s, face, &checker, &r, "face");
    compare_triangle(&s, face + 3, &checker, &r, "face");
    kos_g3d_draw_triangles(&s.ctx, face, 6);
    save_ppm(&s, "tex_tilted");
    printf("     tilted face: %d pixels compared, %d off, %d at a texel boundary; affine would differ at %d\n",
           r.compared, r.bad, r.near_boundary, r.affine_differs);
    CHECK("face turned 60 degrees: every texel as the perspective-correct reference",
          r.bad == 0 && r.compared > 400);
    CHECK("... and the correction matters: affine mapping would differ at over 10% of its pixels",
          r.affine_differs * 10 > r.compared);

    /* A floor from behind the camera to far away (clipped by the near plane) */
    Cmp f = { 0, 0, 0, 0 };
    const kos_g3d_vertex_t floor_[6] = {
        VT(-6, -1, 3, 0, 0), VT(6, -1, 3, 6, 0), VT(6, -1, -40, 6, 43),
        VT(-6, -1, 3, 0, 0), VT(6, -1, -40, 6, 43), VT(-6, -1, -40, 0, 43),
    };
    scene_init(&s, 96, 72);
    kos_g3d_set_texture(&s.ctx, &checker);
    compare_triangle(&s, floor_, &checker, &f, "floor");
    compare_triangle(&s, floor_ + 3, &checker, &f, "floor");
    kos_g3d_draw_triangles(&s.ctx, floor_, 6);
    save_ppm(&s, "tex_floor");
    printf("     floor: %d pixels compared, %d off, %d at a texel boundary\n", f.compared, f.bad, f.near_boundary);
    CHECK("textured floor crossing the near plane matches the reference", f.bad == 0 && f.compared > 1000);

    /* Random textured triangles and cameras */
    Cmp z = { 0, 0, 0, 0 };
    kos_g3d_texture_t t16 = make_texture(16, 8);
    for (int i = 0; i < 300; ++i) {
        scene_init(&s, 64, 48);
        const double ex = RND(-2, 2), ey = RND(-2, 2), ez = RND(0, 3), tx = RND(-2, 2), ty = RND(-2, 2), tz = RND(-8, -4);
        set_camera(&s, ex, ey, ez, tx, ty, tz);
        kos_g3d_set_texture(&s.ctx, &t16);
        kos_g3d_vertex_t t[3];
        for (int k = 0; k < 3; ++k) {
            const double x = RND(-6, 6), y = RND(-6, 6), z = RND(-14, 2), u = RND(-40, 40), v = RND(-40, 40);
            t[k] = VT(x, y, z, u, v);
        }
        compare_triangle(&s, t, &t16, &z, "random");
    }
    printf("     random: %d pixels compared, %d off, %d at a texel boundary\n", z.compared, z.bad, z.near_boundary);
    CHECK("300 random textured triangles (uv -40..40) match the reference", z.bad == 0 && z.compared > 5000);
}

static void test_invalid_and_untextured(void) {
    static Scene s;
    scene_init(&s, 64, 64);
    static uint32_t px8[8 * 8 + 1];
    const kos_g3d_texture_t good = { px8, 8, 8, 32 };
    const kos_g3d_texture_t bad[] = {
        { px8, 3, 8, 32 },               /* width not a power of two */
        { px8, 8, 6, 32 },               /* height not a power of two */
        { px8, 0, 8, 32 },               /* zero */
        { px8, 2048, 1, 8192 },          /* over KOS_G3D_MAX_TEXTURE */
        { px8, 8, 8, 28 },               /* stride under width * 4 */
        { px8, 8, 8, 34 },               /* stride not a multiple of 4 */
        { NULL, 8, 8, 32 },              /* no pixels */
        { (const uint32_t*)((const uint8_t*)px8 + 2), 8, 8, 32 },   /* misaligned */
    };
    int all_rejected = 1;
    kos_g3d_set_texture(&s.ctx, &good);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i)
        all_rejected &= kos_g3d_set_texture(&s.ctx, &bad[i]) == KOS_GFX_E_INVALID && s.ctx.texture == &good;
    kos_g3d_context_t blank;
    memset(&blank, 0, sizeof blank);
    CHECK("invalid textures rejected (sizes, stride, null, misaligned); the current texture stays",
          all_rejected && kos_g3d_set_texture(&blank, &good) == KOS_GFX_E_INVALID);

    /* Texture NULL: vertex colours again; textured then untextured in one frame */
    kos_g3d_texture_t t8 = make_texture(8, 8);
    kos_g3d_vertex_t q[6];
    square(q, -2, 0, 0, 1, 1);
    for (int i = 0; i < 6; ++i) q[i].color = 0x00C08040;
    scene_init(&s, 64, 64);
    kos_g3d_set_texture(&s.ctx, &t8);
    kos_g3d_draw_triangles(&s.ctx, q, 3);
    kos_g3d_set_texture(&s.ctx, NULL);
    kos_g3d_draw_triangles(&s.ctx, q + 3, 3);
    uint32_t coloured = 0, textured = 0;
    for (uint32_t i = 0; i < 64 * 64; ++i) {
        coloured += s.color[i] == 0x00C08040;
        textured += (s.color[i] & 0xFFF00003u) == 1u && s.color[i] != BG;
    }
    CHECK("set_texture(NULL) returns to vertex colours: half textured, half coloured, 1024 pixels",
          coloured + textured == 1024 && coloured > 400 && textured > 400);

    /* Huge uv spans are clamped without overflow (sanitizers watch) */
    scene_init(&s, 64, 64);
    kos_g3d_set_texture(&s.ctx, &t8);
    kos_g3d_vertex_t h[3] = { VT(-1, -1, -2, -30000, 30000), VT(1, -1, -2, 30000, -30000), VT(0, 1, -2, 0, 0) };
    CHECK("uv spanning +-30000 repeats: drawn, clamped, no overflow",
          kos_g3d_draw_triangles(&s.ctx, h, 3) == KOS_GFX_OK && s.ctx.stats_pixels > 0);
}

/* ------------------------------------------------------------- tinting */

/* round(t * c / 255), the rule of KOS_G3D_TEXTURE_MODULATE, per channel */
static uint32_t tint(uint32_t texel_rgb, uint32_t colour) {
    uint32_t out = 0;
    for (int sh = 0; sh <= 16; sh += 8) {
        const uint32_t t = (texel_rgb >> sh) & 255u, c = (colour >> sh) & 255u;
        out |= (uint32_t)floor(t * c / 255.0 + 0.5) << sh;
    }
    return out;
}

/* Draw `n` triangles into `s` (64x48, camera set by the caller) with a
   texture or none, in a texture mode, and copy the picture to `out` */
static void draw_into(Scene* s, const kos_g3d_vertex_t* v, int n, const kos_g3d_texture_t* tex, uint32_t mode,
                      uint32_t* out) {
    kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, BG);
    kos_g3d_set_texture(&s->ctx, tex);
    kos_g3d_set_texture_mode(&s->ctx, mode);
    kos_g3d_draw_triangles(&s->ctx, v, (uint32_t)n * 3u);
    memcpy(out, s->color, sizeof(uint32_t) * s->t.width * s->t.height);
}

static void test_modulate(void) {
    static Scene s;
    static uint32_t plain[MAXW * MAXH], tinted[MAXW * MAXH], coloured[MAXW * MAXH];
    kos_g3d_texture_t t8 = make_texture(8, 8);

    /* One colour over the whole square: every pixel is its texel times it */
    static const uint32_t colours[] = { 0xFFFFFF, 0x000000, 0x808080, 0x10C0F7, 0x017F80, 0xFF0000 };
    int exact = 1, white_same = 1;
    for (size_t c = 0; c < sizeof colours / sizeof colours[0]; ++c) {
        kos_g3d_vertex_t q[6];
        square(q, -2, 0, 0, 1, 1);
        for (int i = 0; i < 6; ++i) q[i].color = colours[c];
        scene_init(&s, 64, 64);
        draw_into(&s, q, 2, &t8, KOS_G3D_TEXTURE_REPLACE, plain);
        draw_into(&s, q, 2, &t8, KOS_G3D_TEXTURE_MODULATE, tinted);
        for (uint32_t i = 0; i < 64 * 64; ++i) {
            const uint32_t want = plain[i] == BG ? BG : tint(plain[i], colours[c]);
            if (tinted[i] != want) {
                if (exact) printf("     colour %06x: pixel %u = %06x, want %06x\n", colours[c], i, tinted[i], want);
                exact = 0;
            }
            if (colours[c] == 0xFFFFFF && tinted[i] != plain[i]) white_same = 0;
        }
    }
    CHECK("modulate, one colour: every pixel is round(texel * colour / 255), 6 colours", exact);
    CHECK("modulate with white: the same picture as replace", white_same);

    /* A white texture under colours that vary: the same pixels as the same
       triangles without a texture, at an angle and crossing the near plane */
    static uint32_t white[8 * 8];
    for (int i = 0; i < 64; ++i) white[i] = 0x00FFFFFFu;
    const kos_g3d_texture_t tw = { white, 8, 8, 32 };
    int gouraud_same = 1, combined = 1, random_drawn = 0;
    for (int i = 0; i < 200; ++i) {
        scene_init(&s, 64, 48);
        set_camera(&s, RND(-2, 2), RND(-2, 2), RND(0, 3), RND(-2, 2), RND(-2, 2), RND(-8, -4));
        kos_g3d_vertex_t t[6];
        for (int k = 0; k < 6; ++k) {
            t[k] = VT(RND(-6, 6), RND(-6, 6), RND(-14, 2), RND(-4, 4), RND(-4, 4));
            t[k].color = ((uint32_t)RND(0, 255.99) << 16) | ((uint32_t)RND(0, 255.99) << 8) | (uint32_t)RND(0, 255.99);
        }
        draw_into(&s, t, 2, NULL, KOS_G3D_TEXTURE_MODULATE, coloured);
        draw_into(&s, t, 2, &tw, KOS_G3D_TEXTURE_MODULATE, tinted);
        for (uint32_t p = 0; p < 64 * 48; ++p) {
            if (coloured[p] != BG) ++random_drawn;
            if (tinted[p] != coloured[p]) {
                if (gouraud_same) printf("     white texture, triangles %d: pixel %u = %06x, untextured %06x\n", i, p,
                                         tinted[p], coloured[p]);
                gouraud_same = 0;
            }
        }
        /* The checkerboard under the same colours: texel (replace) times
           colour (untextured), pixel for pixel */
        draw_into(&s, t, 2, &t8, KOS_G3D_TEXTURE_REPLACE, plain);
        draw_into(&s, t, 2, &t8, KOS_G3D_TEXTURE_MODULATE, tinted);
        for (uint32_t p = 0; p < 64 * 48; ++p) {
            const uint32_t want = plain[p] == BG ? BG : tint(plain[p], coloured[p]);
            if (tinted[p] != want) {
                if (combined) printf("     texture, triangles %d: pixel %u = %06x, want %06x\n", i, p, tinted[p], want);
                combined = 0;
            }
        }
    }
    CHECK("modulate, a white texture: the very pixels of untextured triangles (200 random pairs)",
          gouraud_same && random_drawn > 20000);
    CHECK("modulate, a texture under varying colours: texel times interpolated colour, pixel for pixel", combined);

    /* The setting: kept by culling and the other way round, bad ones refused */
    scene_init(&s, 64, 64);
    kos_g3d_context_t blank;
    memset(&blank, 0, sizeof blank);
    const int api = kos_g3d_set_texture_mode(&blank, KOS_G3D_TEXTURE_MODULATE) == KOS_GFX_E_INVALID &&
                    kos_g3d_set_texture_mode(&s.ctx, KOS_G3D_TEXTURE_MODULATE) == KOS_GFX_OK &&
                    kos_g3d_set_texture_mode(&s.ctx, 2) == KOS_GFX_E_UNSUPPORTED &&
                    kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_FRONT) == KOS_GFX_OK &&
                    (s.ctx.cull & G3D_STATE_MODULATE) && (s.ctx.cull & G3D_CULL_MASK) == KOS_G3D_CULL_FRONT &&
                    kos_g3d_set_texture_mode(&s.ctx, KOS_G3D_TEXTURE_REPLACE) == KOS_GFX_OK &&
                    s.ctx.cull == KOS_G3D_CULL_FRONT;
    CHECK("set_texture_mode: refused without init and for an unknown mode; culling and mode kept apart", api);
    kos_g3d_context_t fresh;
    memset(&fresh, 0xA5, sizeof fresh);
    kos_g3d_init(&fresh, &s.t, s.depth, sizeof s.depth);
    CHECK("a new context starts in KOS_G3D_TEXTURE_REPLACE, culling back faces", fresh.cull == KOS_G3D_CULL_BACK);

    /* Untextured triangles are the same in both modes */
    kos_g3d_vertex_t q[6];
    square(q, -2, 0, 0, 1, 1);
    q[0].color = 0xFF0000; q[1].color = 0x00FF00; q[2].color = 0x0000FF;
    scene_init(&s, 64, 64);
    draw_into(&s, q, 2, NULL, KOS_G3D_TEXTURE_REPLACE, plain);
    draw_into(&s, q, 2, NULL, KOS_G3D_TEXTURE_MODULATE, tinted);
    CHECK("untextured triangles: the same in both modes", memcmp(plain, tinted, 64 * 64 * 4) == 0);
    save_ppm(&s, "tex_modulate");
}

static void test_golden(void) {
    static Scene s;
    /* An 8x8 checkerboard with texel (0, 0) red, to see each face's orientation */
    static uint32_t board[8 * 8];
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t x = 0; x < 8; ++x) board[y * 8 + x] = ((x ^ y) & 1u) ? 0x00F0F0F0u : 0x003050C0u;
    board[0] = 0x00E02020u;
    const kos_g3d_texture_t t = { board, 8, 8, 32 };
    scene_init(&s, 96, 72);
    set_camera(&s, 2.5, 2, 3.5, 0, 0, 0);
    kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_BACK);
    kos_g3d_set_texture(&s.ctx, &t);
    static const kos_g3d_vertex_t cube[24] = {
#define V4(x0,y0,z0,x1,y1,z1,x2,y2,z2,x3,y3,z3) \
        { FX(x0),FX(y0),FX(z0),0,0,0 }, { FX(x1),FX(y1),FX(z1),KOS_FX_ONE,0,0 }, \
        { FX(x2),FX(y2),FX(z2),KOS_FX_ONE,KOS_FX_ONE,0 }, { FX(x3),FX(y3),FX(z3),0,KOS_FX_ONE,0 }
        V4(-1, 1, 1,   1, 1, 1,   1,-1, 1,  -1,-1, 1),     /* +z: corners top-left first */
        V4( 1, 1, 1,   1, 1,-1,   1,-1,-1,   1,-1, 1),     /* +x */
        V4(-1, 1,-1,   1, 1,-1,   1, 1, 1,  -1, 1, 1),     /* +y */
        V4( 1, 1,-1,  -1, 1,-1,  -1,-1,-1,   1,-1,-1),     /* -z */
        V4(-1, 1,-1,  -1, 1, 1,  -1,-1, 1,  -1,-1,-1),     /* -x */
        V4(-1,-1, 1,   1,-1, 1,   1,-1,-1,  -1,-1,-1),     /* -y */
#undef V4
    };
    uint16_t idx[36];
    for (int f = 0; f < 6; ++f) {
        const uint16_t b = (uint16_t)(f * 4);
        const uint16_t tri[6] = { b, (uint16_t)(b + 3), (uint16_t)(b + 2), b, (uint16_t)(b + 2), (uint16_t)(b + 1) };
        memcpy(&idx[f * 6], tri, sizeof tri);
    }
    kos_g3d_mat4_t m;
    kos_g3d_mat4_rotate_y(&m, KOS_G3D_DEG(20));
    kos_g3d_set_model(&s.ctx, &m);
    kos_g3d_draw_indexed(&s.ctx, cube, 24, idx, 36);
    uint32_t hsh = 2166136261u;
    for (uint32_t i = 0; i < 96 * 72; ++i) { hsh ^= s.color[i]; hsh *= 16777619u; }
    save_ppm(&s, "tex_cube");
    printf("     golden textured cube hash %08x, %u triangles\n", hsh, s.ctx.stats_triangles);
    CHECK("golden textured cube: three faces, hash unchanged", s.ctx.stats_triangles == 6 && hsh == 0x1be05dc5u);
}

int main(void) {
    test_exact();
    test_perspective();
    test_invalid_and_untextured();
    test_modulate();
    test_golden();
    printf("gfx3d texture tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
