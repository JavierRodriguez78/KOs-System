/* Tests of the libgfx3d depth buffer, run on the build machine like the
 * other gfx3d tests.
 *
 * The depth stored for a pixel must be z / w of the triangle at the pixel
 * centre (compared with a double-precision computation), the nearest
 * triangle must win whatever the drawing order, the buffer must be cleared
 * between frames and unsupported sizes rejected.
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

#define W 80
#define H 60
#define BG 0x00102030u

typedef struct {
    uint32_t color[W * H];
    uint32_t depth[W * H + 1];      /* one spare word to test misalignment */
    kos_g3d_target_t t;
    kos_g3d_context_t ctx;
} Scene;

/* 80x60 target with depth, fov 70 degrees, near 0.5, far 50, camera at
   (0, 1, 4) looking at the origin, no culling */
static void scene_init(Scene* s) {
    s->t.pixels = s->color;
    s->t.width = W;
    s->t.height = H;
    s->t.stride = W * 4;
    memset(s->depth, 0, sizeof s->depth);       /* garbage init must clear */
    if (kos_g3d_init(&s->ctx, &s->t, s->depth, W * H * 4) != KOS_GFX_OK) { printf("init failed\n"); exit(2); }
    kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR, BG);
    kos_g3d_mat4_t p, v;
    kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(70), KOS_FX_RATIO(W, H), KOS_FX(0.5), KOS_FX_INT(50));
    kos_g3d_set_projection(&s->ctx, &p);
    kos_g3d_vec3_t eye = { 0, KOS_FX_ONE, KOS_FX_INT(4) }, at = { 0, 0, 0 }, up = { 0, KOS_FX_ONE, 0 };
    kos_g3d_mat4_look_at(&v, &eye, &at, &up);
    kos_g3d_set_view(&s->ctx, &v);
    kos_g3d_set_cull(&s->ctx, KOS_G3D_CULL_NONE);
}

static kos_g3d_vertex_t VX(double x, double y, double z, uint32_t c) {
    kos_g3d_vertex_t v = { FX(x), FX(y), FX(z), 0, 0, c };
    return v;
}

static uint32_t count_color(const Scene* s, uint32_t c) {
    uint32_t n = 0;
    for (int i = 0; i < W * H; ++i) n += s->color[i] == c;
    return n;
}

static void save_ppm(const Scene* s, const char* name) {
    const char* dir = getenv("G3D_TEST_PPM");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %d %d 255\n", W, H);
    for (int i = 0; i < W * H; ++i) {
        const uint32_t c = s->color[i];
        fputc((int)((c >> 16) & 255), f); fputc((int)((c >> 8) & 255), f); fputc((int)(c & 255), f);
    }
    fclose(f);
}

/* ------------------------------------------------------------------ reference */

/* z / w of the plane through a triangle, at the centre of pixel (px, py),
   in doubles from the context's matrices; returns 0 if the triangle is
   edge-on. Uses the plane equation in view space and the ray through the
   pixel centre, independent of the library's interpolation. */
static int ref_depth(const kos_g3d_context_t* c, const kos_g3d_vertex_t* tri, int px_, int py_, double* out) {
    double mv[16];                                /* view * model */
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            mv[i * 4 + j] = 0;
            for (int k = 0; k < 4; ++k) mv[i * 4 + j] += D(c->view.m[i * 4 + k]) * D(c->model.m[k * 4 + j]);
        }
    double p[3][3];
    for (int v = 0; v < 3; ++v) {
        const double m[4] = { D(tri[v].x), D(tri[v].y), D(tri[v].z), 1 };
        for (int r = 0; r < 3; ++r) p[v][r] = mv[r * 4] * m[0] + mv[r * 4 + 1] * m[1] + mv[r * 4 + 2] * m[2] + mv[r * 4 + 3];
    }
    const double e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
    const double e2[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
    const double n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
    /* Ray direction through the pixel centre in view space (z = -1) */
    const double ndc_x = (px_ + 0.5) / W * 2 - 1, ndc_y = 1 - (py_ + 0.5) / H * 2;
    const double dir[3] = { ndc_x / D(c->projection.m[0]), ndc_y / D(c->projection.m[5]), -1 };
    const double den = n[0] * dir[0] + n[1] * dir[1] + n[2] * dir[2];
    if (fabs(den) < 1e-12) return 0;
    const double t = (n[0] * p[0][0] + n[1] * p[0][1] + n[2] * p[0][2]) / den;
    const double ze = t * dir[2];                 /* view-space z of the hit, negative */
    const double zc = D(c->projection.m[10]) * ze + D(c->projection.m[11]), wc = -ze;
    *out = zc / wc;
    return 1;
}

/* ------------------------------------------------------------------ cases */

/* Draw `first` then `second` and the other way round: identical images */
static int same_both_orders(const kos_g3d_vertex_t* a, uint32_t na, const kos_g3d_vertex_t* b, uint32_t nb,
                            const char* name, uint32_t* differ) {
    static Scene s1, s2;
    scene_init(&s1);
    scene_init(&s2);
    kos_g3d_draw_triangles(&s1.ctx, a, na);
    kos_g3d_draw_triangles(&s1.ctx, b, nb);
    kos_g3d_draw_triangles(&s2.ctx, b, nb);
    kos_g3d_draw_triangles(&s2.ctx, a, na);
    uint32_t d = 0;
    for (int i = 0; i < W * H; ++i) d += s1.color[i] != s2.color[i] || s1.depth[i] != s2.depth[i];
    *differ = d;
    if (name) { save_ppm(&s1, name); }
    return d == 0;
}

static void test_order(void) {
    uint32_t d1, d2, d3;
    /* A red square in front of a larger green one, overlapping */
    const kos_g3d_vertex_t front[6] = {
        VX(-1, -1, 0.5, 0xFF0000), VX(1, -1, 0.5, 0xFF0000), VX(1, 1, 0.5, 0xFF0000),
        VX(-1, -1, 0.5, 0xFF0000), VX(1, 1, 0.5, 0xFF0000), VX(-1, 1, 0.5, 0xFF0000),
    };
    const kos_g3d_vertex_t back[6] = {
        VX(-0.5, -1.5, -1, 0x00FF00), VX(2.5, -1.5, -1, 0x00FF00), VX(2.5, 1.5, -1, 0x00FF00),
        VX(-0.5, -1.5, -1, 0x00FF00), VX(2.5, 1.5, -1, 0x00FF00), VX(-0.5, 1.5, -1, 0x00FF00),
    };
    const int o1 = same_both_orders(front, 6, back, 6, "depth_overlap", &d1);
    static Scene s;
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, back, 6);
    kos_g3d_draw_triangles(&s.ctx, front, 6);
    const uint32_t red_last = count_color(&s, 0xFF0000);
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, front, 6);
    const uint32_t red_first = count_color(&s, 0xFF0000);
    kos_g3d_draw_triangles(&s.ctx, back, 6);
    const uint32_t red_after = count_color(&s, 0xFF0000);
    CHECK("overlapping squares: same image in both orders, the near one never covered",
          o1 && red_last == red_first && red_after == red_first && red_first > 100);

    /* Two triangles piercing each other: each is in front over part of the overlap */
    const kos_g3d_vertex_t ta[3] = { VX(-2, -1, -1.5, 0xFF8000), VX(2, -1, 1.0, 0xFF8000), VX(0, 2, -0.25, 0xFF8000) };
    const kos_g3d_vertex_t tb[3] = { VX(-2, 0.5, 1.0, 0x0080FF), VX(2, 0.5, -1.5, 0x0080FF), VX(0, -1.8, -0.25, 0x0080FF) };
    const int o2 = same_both_orders(ta, 3, tb, 3, "depth_pierce", &d2);
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, ta, 3);
    kos_g3d_draw_triangles(&s.ctx, tb, 3);
    const uint32_t na = count_color(&s, 0xFF8000), nb = count_color(&s, 0x0080FF);
    CHECK("triangles piercing each other: same image in both orders, both partly visible",
          o2 && na > 50 && nb > 50);

    /* Random pairs of opaque triangles: same image in both orders */
    uint32_t rng = 777, worst = 0, total = 0;
    for (int i = 0; i < 300; ++i) {
        kos_g3d_vertex_t r[6];
        for (int k = 0; k < 6; ++k) {
            double c[3];
            for (int j = 0; j < 3; ++j) { rng = rng * 1103515245u + 12345u; c[j] = ((rng >> 8) & 0xFFFF) / 65535.0 * 6 - 3; }
            r[k] = VX(c[0], c[1], c[2] - 0.5, k < 3 ? 0xFFFF00u : 0x00FFFFu);
        }
        same_both_orders(r, 3, r + 3, 3, NULL, &d3);
        total += d3;
        if (d3 > worst) worst = d3;
    }
    printf("     random pairs: %u pixels differ between orders in 300 pairs\n", total);
    CHECK("300 random pairs of triangles: same image in both drawing orders", total == 0);
}

static void test_values(void) {
    static Scene s;
    /* A tilted quad going from near the camera to far away: stored depth =
       z / w at the pixel centre. Corners are snapped to 1/256 pixel, so the
       tolerance is 2^-18 plus what the depth changes over 1/128 pixel there. */
    const kos_g3d_vertex_t q[6] = {
        VX(-3, -1, 3.2, 0xFFFFFF), VX(3, -1, 3.2, 0xFFFFFF), VX(4, 2, -30, 0xFFFFFF),
        VX(-3, -1, 3.2, 0xFFFFFF), VX(4, 2, -30, 0xFFFFFF), VX(-4, 2, -30, 0xFFFFFF),
    };
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    double worst = 0;
    uint32_t checked = 0, minz = 0xFFFFFFFFu, maxz = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const uint32_t z = s.depth[y * W + x];
            if (z == G3D_DEPTH_CLEAR) continue;
            double want, wx, wy;
            if (!ref_depth(&s.ctx, q, x, y, &want) || !ref_depth(&s.ctx, q, x + 1, y, &wx) ||
                !ref_depth(&s.ctx, q, x, y + 1, &wy)) continue;
            const double tol = 1.0 / (1 << 18) + (fabs(wx - want) + fabs(wy - want)) / 128;
            const double err = fabs(z / (double)G3D_DEPTH_ONE - want) / tol;   /* in tolerances */
            if (err > worst) worst = err;
            if (z < minz) minz = z;
            if (z > maxz) maxz = z;
            ++checked;
        }
    printf("     depth: %u pixels, worst error %.2f of the tolerance, depth range %.4f..%.4f\n", checked, worst,
           minz / (double)G3D_DEPTH_ONE, maxz / (double)G3D_DEPTH_ONE);
    CHECK("stored depth is z / w at the pixel centre, over the depth range", checked > 1000 && worst <= 1.0);
    save_ppm(&s, "depth_values");

    /* Same depth: the first triangle drawn stays */
    const kos_g3d_vertex_t t1[3] = { VX(-1, -1, 0, 0xFF0000), VX(1, -1, 0, 0xFF0000), VX(0, 1, 0, 0xFF0000) };
    kos_g3d_vertex_t t2[3];
    for (int i = 0; i < 3; ++i) { t2[i] = t1[i]; t2[i].color = 0x0000FF; }
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, t1, 3);
    const uint32_t first = count_color(&s, 0xFF0000);
    kos_g3d_draw_triangles(&s.ctx, t2, 3);
    CHECK("equal depth: the first triangle drawn stays", first > 0 && count_color(&s, 0xFF0000) == first &&
          count_color(&s, 0x0000FF) == 0 && s.ctx.stats_pixels == first);

    /* Far plane: geometry exactly beyond it is clipped, just inside is drawn */
    const kos_g3d_vertex_t far_in[3] = { VX(-30, -20, -45, 0xFFFFFF), VX(30, -20, -45, 0xFFFFFF), VX(0, 30, -45, 0xFFFFFF) };
    const kos_g3d_vertex_t far_out[3] = { VX(-30, -20, -47, 0xFFFFFF), VX(30, -20, -47, 0xFFFFFF), VX(0, 30, -47, 0xFFFFFF) };
    kos_g3d_mat4_t ahead;                         /* camera at (0, 0, 4) looking down -Z: far plane at z = -46 */
    kos_g3d_mat4_translate(&ahead, 0, 0, KOS_FX_INT(-4));
    scene_init(&s);
    kos_g3d_set_view(&s.ctx, &ahead);
    kos_g3d_draw_triangles(&s.ctx, far_in, 3);
    uint32_t in_max = 0;
    for (int i = 0; i < W * H; ++i) if (s.depth[i] != G3D_DEPTH_CLEAR && s.depth[i] > in_max) in_max = s.depth[i];
    const uint32_t drew_in = s.ctx.stats_pixels;
    scene_init(&s);
    kos_g3d_set_view(&s.ctx, &ahead);
    kos_g3d_draw_triangles(&s.ctx, far_out, 3);
    CHECK("near the far plane: inside drawn with depth <= 1, beyond not drawn",
          drew_in > 0 && in_max <= G3D_DEPTH_ONE && s.ctx.stats_pixels == 0);
}

static void test_clear(void) {
    static Scene s;
    const kos_g3d_vertex_t nearq[6] = {
        VX(-1, -1, 1, 0xFF0000), VX(1, -1, 1, 0xFF0000), VX(1, 1, 1, 0xFF0000),
        VX(-1, -1, 1, 0xFF0000), VX(1, 1, 1, 0xFF0000), VX(-1, 1, 1, 0xFF0000),
    };
    kos_g3d_vertex_t farq[6];
    for (int i = 0; i < 6; ++i) { farq[i] = nearq[i]; farq[i].z = FX(-2); farq[i].color = 0x0000FF; }

    /* Frame 1 draws the near square; frame 2, after clearing, only the far one */
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, nearq, 6);
    kos_g3d_clear(&s.ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, BG);
    kos_g3d_draw_triangles(&s.ctx, farq, 6);
    const uint32_t blue = count_color(&s, 0x0000FF);
    int all_clear = 1;
    for (int i = 0; i < W * H; ++i)
        if (s.color[i] == BG && s.depth[i] != G3D_DEPTH_CLEAR) all_clear = 0;
    CHECK("depth cleared between frames: the far square of frame 2 is drawn whole, background at farthest",
          blue > 100 && all_clear);

    /* Clearing only the colour keeps the depth: the far square stays hidden
       where the near one was (why depth must be cleared every frame) */
    scene_init(&s);
    kos_g3d_draw_triangles(&s.ctx, nearq, 6);
    const uint32_t near_px = count_color(&s, 0xFF0000);
    kos_g3d_clear(&s.ctx, KOS_G3D_CLEAR_COLOR, BG);
    kos_g3d_draw_triangles(&s.ctx, farq, 6);
    CHECK("colour-only clear keeps depth: the far square is hidden behind the old one",
          near_px > blue && count_color(&s, 0x0000FF) == 0 && count_color(&s, BG) == W * H);

    /* init clears the depth buffer even if it held garbage (zeros: nearest) */
    scene_init(&s);
    int init_clear = 1;
    for (int i = 0; i < W * H; ++i) init_clear &= s.depth[i] == G3D_DEPTH_CLEAR;
    kos_g3d_draw_triangles(&s.ctx, farq, 6);
    CHECK("init clears the depth buffer: the first frame draws", init_clear && count_color(&s, 0x0000FF) == blue);

    /* Without depth: painter's order, the last triangle drawn wins */
    static uint32_t color[W * H];
    kos_g3d_target_t t = { color, W, H, W * 4 };
    kos_g3d_context_t c;
    kos_g3d_init(&c, &t, NULL, 0);
    kos_g3d_set_projection(&c, &s.ctx.projection);
    kos_g3d_set_view(&c, &s.ctx.view);
    kos_g3d_set_cull(&c, KOS_G3D_CULL_NONE);
    kos_g3d_clear(&c, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, BG);
    kos_g3d_draw_triangles(&c, nearq, 6);
    kos_g3d_draw_triangles(&c, farq, 6);
    uint32_t red = 0, blue2 = 0;
    for (int i = 0; i < W * H; ++i) { red += color[i] == 0xFF0000; blue2 += color[i] == 0x0000FF; }
    CHECK("no depth buffer: triangles painted in order (the far one drawn over the near one)",
          blue2 == blue && red == near_px - blue);
}

static void test_sizes(void) {
    static Scene s;
    static uint32_t color[1025 * 2], depth[1025 * 2 + 1];
    kos_g3d_context_t c;
    kos_g3d_target_t t = { s.color, W, H, W * 4 };
    kos_g3d_target_t wide = { color, 1025, 2, 1025 * 4 };
    kos_g3d_target_t zero = { s.color, 0, H, W * 4 };
    kos_g3d_target_t ok_max = { color, 1024, 2, 1024 * 4 };
    const int rejected =
        kos_g3d_init(&c, &t, s.depth, W * H * 4 - 4) == KOS_GFX_E_INVALID &&       /* one value short */
        kos_g3d_init(&c, &t, s.depth, 0) == KOS_GFX_E_INVALID &&
        kos_g3d_init(&c, &t, (uint32_t*)((uint8_t*)s.depth + 2), W * H * 4) == KOS_GFX_E_INVALID &&   /* misaligned */
        kos_g3d_init(&c, &wide, depth, sizeof depth) == KOS_GFX_E_INVALID &&      /* over KOS_G3D_MAX_SIZE */
        kos_g3d_init(&c, &zero, s.depth, sizeof s.depth) == KOS_GFX_E_INVALID;
    const int accepted =
        kos_g3d_init(&c, &t, s.depth, W * H * 4) == KOS_GFX_OK &&
        kos_g3d_init(&c, &t, s.depth, sizeof s.depth) == KOS_GFX_OK &&            /* bigger is fine */
        kos_g3d_init(&c, &ok_max, depth, KOS_G3D_DEPTH_BYTES(1024, 2)) == KOS_GFX_OK &&
        kos_g3d_init(&c, &t, NULL, 0) == KOS_GFX_OK;
    CHECK("init rejects a depth buffer too small or misaligned and targets out of range; accepts exact sizes",
          rejected && accepted);
    kos_g3d_init(&c, &t, s.depth, W * H * 4);
    CHECK("clear rejects unknown flags", kos_g3d_clear(&c, 0x4, 0) == KOS_GFX_E_UNSUPPORTED);

    /* The library writes depth only inside width * height values */
    for (size_t i = 0; i < sizeof depth / 4; ++i) depth[i] = 0xABCDEF01u;
    kos_g3d_target_t small = { color, 16, 8, 16 * 4 };
    kos_g3d_init(&c, &small, depth, KOS_G3D_DEPTH_BYTES(16, 8));
    kos_g3d_set_cull(&c, KOS_G3D_CULL_NONE);
    kos_g3d_mat4_t proj;
    kos_g3d_mat4_perspective(&proj, KOS_G3D_DEG(60), KOS_FX_INT(2), KOS_FX(0.5), KOS_FX_INT(10));
    kos_g3d_set_projection(&c, &proj);
    const kos_g3d_vertex_t big[3] = { VX(-9000, -9000, -0.75, 1), VX(9000, -9000, -0.75, 1), VX(0, 9000, -0.75, 1) };
    kos_g3d_draw_triangles(&c, big, 3);
    kos_g3d_clear(&c, KOS_G3D_CLEAR_DEPTH, 0);
    int outside_untouched = 1;
    for (size_t i = 16 * 8; i < sizeof depth / 4; ++i) outside_untouched &= depth[i] == 0xABCDEF01u;
    CHECK("drawing and clearing write no depth value past width * height", outside_untouched && c.stats_pixels == 16 * 8);

    /* destroy forgets the buffers: drawing fails and touches nothing */
    scene_init(&s);
    kos_g3d_destroy(&s.ctx);
    memset(s.depth, 0x5A, sizeof s.depth);
    memset(s.color, 0x5A, sizeof s.color);
    const kos_g3d_vertex_t tri[3] = { VX(-1, -1, 0, 0xFF0000), VX(1, -1, 0, 0xFF0000), VX(0, 1, 0, 0xFF0000) };
    const int r1 = kos_g3d_draw_triangles(&s.ctx, tri, 3), r2 = kos_g3d_clear(&s.ctx, KOS_G3D_CLEAR_DEPTH, 0);
    int untouched = 1;
    for (int i = 0; i < W * H; ++i) untouched &= s.depth[i] == 0x5A5A5A5Au && s.color[i] == 0x5A5A5A5Au;
    CHECK("after destroy: calls fail, the old buffers are never touched", r1 == KOS_GFX_E_INVALID &&
          r2 == KOS_GFX_E_INVALID && untouched);
}

static void test_golden(void) {
    static Scene s;
    scene_init(&s);
    kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_BACK);
    static const kos_g3d_vertex_t cube_v[8] = {
        { FX(-1), FX(-1), FX(-1), 0, 0, 0xFF0000 }, { FX(1), FX(-1), FX(-1), 0, 0, 0x00FF00 },
        { FX(1), FX(1), FX(-1), 0, 0, 0x0000FF },   { FX(-1), FX(1), FX(-1), 0, 0, 0xFFFF00 },
        { FX(-1), FX(-1), FX(1), 0, 0, 0xFF00FF },  { FX(1), FX(-1), FX(1), 0, 0, 0x00FFFF },
        { FX(1), FX(1), FX(1), 0, 0, 0xFFFFFF },    { FX(-1), FX(1), FX(1), 0, 0, 0x808080 },
    };
    static const uint16_t cube_i[36] = {
        0, 3, 2, 0, 2, 1,   4, 5, 6, 4, 6, 7,   0, 4, 7, 0, 7, 3,
        1, 2, 6, 1, 6, 5,   3, 7, 6, 3, 6, 2,   0, 1, 5, 0, 5, 4,
    };
    /* Two interpenetrating cubes */
    kos_g3d_mat4_t r, t, m;
    kos_g3d_mat4_rotate_y(&r, KOS_G3D_DEG(30));
    kos_g3d_mat4_translate(&t, KOS_FX(-0.6), 0, 0);
    kos_g3d_mat4_mul(&m, &t, &r);
    kos_g3d_set_model(&s.ctx, &m);
    kos_g3d_draw_indexed(&s.ctx, cube_v, 8, cube_i, 36);
    kos_g3d_mat4_rotate_x(&r, KOS_G3D_DEG(40));
    kos_g3d_mat4_translate(&t, KOS_FX(0.7), KOS_FX(0.3), KOS_FX(-0.4));
    kos_g3d_mat4_mul(&m, &t, &r);
    kos_g3d_set_model(&s.ctx, &m);
    kos_g3d_draw_indexed(&s.ctx, cube_v, 8, cube_i, 36);
    uint32_t h = 2166136261u;
    for (int i = 0; i < W * H; ++i) { h ^= s.color[i]; h *= 16777619u; }
    save_ppm(&s, "depth_golden");
    printf("     golden scene hash %08x\n", h);
    CHECK("golden depth scene hash unchanged", h == 0x437ed1d0u);
}

int main(void) {
    test_order();
    test_values();
    test_clear();
    test_sizes();
    test_golden();
    printf("gfx3d depth tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
