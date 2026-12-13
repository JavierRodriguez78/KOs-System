/* Tests of the libgfx3d geometry stage (transform, clip, project, cull) and
 * of its maths, run on the build machine like test_raster.c.
 *
 * Exact cases use scenes whose projection lands on pixel boundaries, so the
 * expected pixels can be worked out by hand. The others compare with a
 * reference pipeline written independently in doubles: the same matrices
 * (multiplied in double), Sutherland-Hodgman clipping in double and a
 * point-in-polygon test at pixel centres. Fixed point rounds differently,
 * so a pixel may differ from the reference only when its centre is within
 * EDGE_TOL pixels of an edge of the reference polygon.
 *
 * Set G3D_TEST_PPM=dir to also write the images as .ppm files. */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g3d_internal.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int g_pass, g_fail;

#define CHECK(name, cond) do { if (cond) { ++g_pass; printf("PASS %s\n", name); } \
                               else { ++g_fail; printf("FAIL %s (%s:%d)\n", name, __FILE__, __LINE__); } } while (0)

#define FX(d) ((kos_fx)lround((d) * 65536.0))
static double D(kos_fx v) { return v / 65536.0; }

/* ------------------------------------------------------------------ images */

#define MAXW 96
#define MAXH 72
#define GUARD 4
#define CANARY 0xDEADBEEFu
#define BG 0x00102030u

typedef struct {
    uint32_t mem[(MAXH + 2 * GUARD) * (MAXW + 2 * GUARD + 2)];
    uint32_t pitch;
    kos_g3d_target_t t;
    kos_g3d_context_t ctx;
} Scene;

/* A w x h target in a canary frame (rows padded by 2), a context with a
   perspective camera: fov 90 degrees, near 0.5, far 100, at the origin */
static void scene_init(Scene* s, uint32_t w, uint32_t h) {
    s->pitch = w + 2 + 2 * GUARD;
    for (size_t i = 0; i < sizeof s->mem / 4; ++i) s->mem[i] = CANARY;
    s->t.pixels = s->mem + GUARD * s->pitch + GUARD;
    s->t.width = w;
    s->t.height = h;
    s->t.stride = s->pitch * 4;
    if (kos_g3d_init(&s->ctx, &s->t, NULL, 0) != KOS_GFX_OK) { printf("init failed\n"); exit(2); }
    kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR, BG);
    kos_g3d_mat4_t p;
    kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(90), (kos_fx)(((int64_t)w << 16) / h), KOS_FX(0.5), KOS_FX_INT(100));
    kos_g3d_set_projection(&s->ctx, &p);
}

static uint32_t px(const Scene* s, uint32_t x, uint32_t y) { return s->t.pixels[y * s->pitch + x]; }

static int canary_intact(const Scene* s) {
    for (uint32_t r = 0; r < s->t.height + 2 * GUARD; ++r)
        for (uint32_t c = 0; c < s->pitch; ++c) {
            const int inside = r >= GUARD && r < GUARD + s->t.height && c >= GUARD && c < GUARD + s->t.width;
            if (!inside && s->mem[r * s->pitch + c] != CANARY) return 0;
        }
    return 1;
}

static uint32_t drawn(const Scene* s) {
    uint32_t n = 0;
    for (uint32_t y = 0; y < s->t.height; ++y)
        for (uint32_t x = 0; x < s->t.width; ++x) n += px(s, x, y) != BG;
    return n;
}

/* Bounding box of the drawn pixels; returns 0 when nothing is drawn */
static int bbox(const Scene* s, int* x0, int* y0, int* x1, int* y1) {
    *x0 = *y0 = 1 << 30; *x1 = *y1 = -1;
    for (uint32_t y = 0; y < s->t.height; ++y)
        for (uint32_t x = 0; x < s->t.width; ++x)
            if (px(s, x, y) != BG) {
                if ((int)x < *x0) *x0 = (int)x;
                if ((int)x > *x1) *x1 = (int)x;
                if ((int)y < *y0) *y0 = (int)y;
                if ((int)y > *y1) *y1 = (int)y;
            }
    return *x1 >= 0;
}

static void save_ppm(const Scene* s, const char* name) {
    const char* dir = getenv("G3D_TEST_PPM");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", s->t.width, s->t.height);
    for (uint32_t y = 0; y < s->t.height; ++y)
        for (uint32_t x = 0; x < s->t.width; ++x) {
            const uint32_t c = px(s, x, y);
            fputc((int)((c >> 16) & 255), f); fputc((int)((c >> 8) & 255), f); fputc((int)(c & 255), f);
        }
    fclose(f);
}

static kos_g3d_vertex_t VX(double x, double y, double z, uint32_t c) {
    kos_g3d_vertex_t v = { FX(x), FX(y), FX(z), 0, 0, c };
    return v;
}

static void set_camera(Scene* s, double ex, double ey, double ez, double tx, double ty, double tz) {
    kos_g3d_vec3_t eye = { FX(ex), FX(ey), FX(ez) }, at = { FX(tx), FX(ty), FX(tz) }, up = { 0, KOS_FX_ONE, 0 };
    kos_g3d_mat4_t v;
    kos_g3d_mat4_look_at(&v, &eye, &at, &up);
    kos_g3d_set_view(&s->ctx, &v);
}

/* ------------------------------------------------------------------ reference */

typedef struct { double v[4]; } RV;      /* clip-space x, y, z, w */

static void ref_mvp(const kos_g3d_context_t* c, double out[16]) {
    const kos_g3d_mat4_t* m[3] = { &c->projection, &c->view, &c->model };
    double acc[16];
    for (int i = 0; i < 16; ++i) acc[i] = D(m[0]->m[i]);
    for (int k = 1; k < 3; ++k) {
        double r[16];
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j) {
                r[i * 4 + j] = 0;
                for (int q = 0; q < 4; ++q) r[i * 4 + j] += acc[i * 4 + q] * D(m[k]->m[q * 4 + j]);
            }
        memcpy(acc, r, sizeof r);
    }
    memcpy(out, acc, sizeof acc);
}

static double ref_plane(const RV* p, int k) {
    const double x = p->v[0], y = p->v[1], z = p->v[2], w = p->v[3];
    switch (k) {
    case 0: return z;  case 1: return w - z;
    case 2: return w + x; case 3: return w - x;
    case 4: return w + y; default: return w - y;
    }
}

/* Clip and project one triangle in doubles: screen polygon in pixels */
static int ref_polygon(const double mvp[16], const kos_g3d_vertex_t* tri[3], uint32_t W, uint32_t H,
                       double sx[16], double sy[16]) {
    RV a[16], b[16];
    int n = 3;
    for (int i = 0; i < 3; ++i) {
        const double p[4] = { D(tri[i]->x), D(tri[i]->y), D(tri[i]->z), 1.0 };
        for (int r = 0; r < 4; ++r)
            a[i].v[r] = mvp[r * 4] * p[0] + mvp[r * 4 + 1] * p[1] + mvp[r * 4 + 2] * p[2] + mvp[r * 4 + 3] * p[3];
    }
    for (int k = 0; k < 6 && n; ++k) {
        int m = 0;
        for (int i = 0; i < n; ++i) {
            const RV* p = &a[i];
            const RV* q = &a[(i + 1) % n];
            const double dp = ref_plane(p, k), dq = ref_plane(q, k);
            if (dp >= 0) b[m++] = *p;
            if ((dp >= 0) != (dq >= 0)) {
                const double t = dp / (dp - dq);
                for (int r = 0; r < 4; ++r) b[m].v[r] = p->v[r] + (q->v[r] - p->v[r]) * t;
                ++m;
            }
        }
        memcpy(a, b, sizeof(RV) * (size_t)m);
        n = m;
    }
    if (n < 3) return 0;
    for (int i = 0; i < n; ++i) {
        sx[i] = (a[i].v[0] / a[i].v[3] + 1) * 0.5 * W;
        sy[i] = (1 - a[i].v[1] / a[i].v[3]) * 0.5 * H;
    }
    return n;
}

static double ref_area(const double* x, const double* y, int n) {
    double a = 0;
    for (int i = 0; i < n; ++i) a += x[i] * y[(i + 1) % n] - x[(i + 1) % n] * y[i];
    return a;
}

/* Inside a convex polygon, and the distance to its nearest edge in pixels */
static int ref_inside(const double* x, const double* y, int n, double px_, double py_, double* edge_dist) {
    const double s = ref_area(x, y, n) > 0 ? 1 : -1;
    int in = 1;
    double best = 1e30;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        const double ex = x[j] - x[i], ey = y[j] - y[i], len = sqrt(ex * ex + ey * ey);
        if (len == 0) continue;
        const double d = s * (ex * (py_ - y[i]) - ey * (px_ - x[i])) / len;
        if (d < 0) in = 0;
        if (fabs(d) < best) best = fabs(d);
    }
    *edge_dist = best;
    return in;
}

#define EDGE_TOL 0.05     /* pixels */

/* Draw triangles one at a time into a fresh scene each and compare coverage
   with the reference; counts disagreements not explained by rounding */
typedef struct { int bad, near_edge, pixels; } Cmp;

static Cmp compare_tris(Scene* s, const kos_g3d_vertex_t* v, uint32_t count, const char* name) {
    Cmp r = { 0, 0, 0 };
    double mvp[16];
    for (uint32_t t = 0; t < count; t += 3) {
        kos_g3d_clear(&s->ctx, KOS_G3D_CLEAR_COLOR, BG);
        kos_g3d_draw_triangles(&s->ctx, &v[t], 3);
        ref_mvp(&s->ctx, mvp);
        const kos_g3d_vertex_t* tri[3] = { &v[t], &v[t + 1], &v[t + 2] };
        double sx[16], sy[16];
        const int n = ref_polygon(mvp, tri, s->t.width, s->t.height, sx, sy);
        const double area = n ? ref_area(sx, sy, n) : 0;
        const int visible = n && ((s->ctx.cull == KOS_G3D_CULL_NONE) ||
                                  (s->ctx.cull == KOS_G3D_CULL_BACK ? area < 0 : area > 0));
        for (uint32_t y = 0; y < s->t.height; ++y)
            for (uint32_t x = 0; x < s->t.width; ++x) {
                double dist = 1e30;
                const int want = visible && ref_inside(sx, sy, n, x + 0.5, y + 0.5, &dist);
                const int got = px(s, x, y) != BG;
                r.pixels += got;
                if (want == got) continue;
                if (dist <= EDGE_TOL) { ++r.near_edge; continue; }
                if (r.bad < 3) printf("     %s tri %u: pixel (%u,%u) %s, edge %.3f px away\n", name, t / 3, x, y,
                                      got ? "drawn, reference empty" : "empty, reference drawn", dist);
                ++r.bad;
            }
        if (!canary_intact(s)) { printf("     %s tri %u: wrote outside the target\n", name, t / 3); ++r.bad; }
    }
    return r;
}

/* ------------------------------------------------------------------ maths */

static void test_math(void) {
    int worst = 0;
    for (int32_t a = 0; a < 65536; ++a) {
        const double ang = a * 2 * M_PI / 65536;
        const int es = abs(kos_g3d_sin(a) - (int)lround(sin(ang) * 65536));
        const int ec = abs(kos_g3d_cos(a) - (int)lround(cos(ang) * 65536));
        if (es > worst) worst = es;
        if (ec > worst) worst = ec;
    }
    printf("     sin/cos worst error %d / 65536\n", worst);
    CHECK("sin and cos of all 65536 angles within 2/65536 of libm", worst <= 2);
    CHECK("sin/cos: exact at quarter turns, negative angles wrap",
          kos_g3d_sin(0) == 0 && kos_g3d_sin(16384) == KOS_FX_ONE && kos_g3d_cos(32768) == -KOS_FX_ONE &&
          kos_g3d_sin(-16384) == -KOS_FX_ONE && kos_g3d_sin(65536 + 100) == kos_g3d_sin(100));

    /* Matrix product against doubles, and aliasing */
    kos_g3d_mat4_t a, b, c, r1, r2;
    kos_g3d_mat4_rotate_x(&a, KOS_G3D_DEG(30));
    kos_g3d_mat4_rotate_y(&b, KOS_G3D_DEG(-75));
    kos_g3d_mat4_translate(&c, KOS_FX(1.5), KOS_FX(-2.25), KOS_FX(10));
    kos_g3d_mat4_mul(&r1, &a, &b);
    kos_g3d_mat4_mul(&r1, &r1, &c);
    double worst_m = 0;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double ab[4], e = 0;
            for (int q = 0; q < 4; ++q) {
                ab[q] = 0;
                for (int k = 0; k < 4; ++k) ab[q] += D(a.m[i * 4 + k]) * D(b.m[k * 4 + q]);
            }
            for (int q = 0; q < 4; ++q) e += ab[q] * D(c.m[q * 4 + j]);
            if (fabs(e - D(r1.m[i * 4 + j])) > worst_m) worst_m = fabs(e - D(r1.m[i * 4 + j]));
        }
    r2 = c;
    kos_g3d_mat4_mul(&r2, &b, &r2);
    kos_g3d_mat4_t r3;
    kos_g3d_mat4_mul(&r3, &b, &c);
    /* A * B rounds each entry by half a unit; times C (entries up to 10) the
       translation column can be off by 0.5 * (1 + 1.5 + 2.25 + 10) units */
    printf("     matrix product worst error %.1f / 65536\n", worst_m * 65536);
    CHECK("matrix product matches doubles within its rounding, output may alias an input",
          worst_m <= 8.0 / 65536 && memcmp(&r2, &r3, sizeof r2) == 0);

    /* Rotations turn the positive axes as documented */
    kos_g3d_mat4_rotate_z(&a, KOS_G3D_DEG(90));
    kos_g3d_mat4_rotate_x(&b, KOS_G3D_DEG(90));
    kos_g3d_mat4_rotate_y(&c, KOS_G3D_DEG(90));
    CHECK("rotations by 90 degrees: z takes x to y, x takes y to z, y takes z to x",
          a.m[4] == KOS_FX_ONE && b.m[9] == KOS_FX_ONE && c.m[2] == KOS_FX_ONE);

    /* Perspective: near plane to z = 0, far plane to z = w, fov 90 -> scale 1 */
    kos_g3d_mat4_t p;
    CHECK("perspective 90 degrees, aspect 1: x and y scale exactly 1",
          kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(90), KOS_FX_ONE, KOS_FX(0.5), KOS_FX_INT(100)) == KOS_GFX_OK &&
          p.m[0] == KOS_FX_ONE && p.m[5] == KOS_FX_ONE && p.m[14] == -KOS_FX_ONE);
    const double zn = D(p.m[10]) * -0.5 + D(p.m[11]), zf = D(p.m[10]) * -100 + D(p.m[11]);
    printf("     near plane z/w = %.6f, far plane z/w = %.6f\n", zn / 0.5, zf / 100);
    CHECK("perspective: near plane at z/w = 0, far plane at z/w = 1", fabs(zn / 0.5) < 1e-3 && fabs(zf / 100 - 1) < 1e-3);
    kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(60), KOS_FX_RATIO(16, 9), KOS_FX(0.1), KOS_FX_INT(1000));
    const double f60 = 1 / tan(KOS_G3D_DEG(60) * M_PI / 65536);   /* cot of half the angle passed */
    CHECK("perspective 60 degrees, 16:9: scales within 1e-4 of cot(fov / 2)",
          fabs(D(p.m[5]) - f60) < 1e-4 && fabs(D(p.m[0]) - f60 * 9 / 16) < 1e-4);
    kos_g3d_mat4_identity(&a);
    b = a;
    /* Across the whole range the scale stays within 0.3% of cot(fov / 2) */
    double worst_rel = 0;
    for (int32_t fov = KOS_G3D_DEG(1); fov <= KOS_G3D_DEG(179); ++fov) {
        if (kos_g3d_mat4_perspective(&p, fov, KOS_FX_ONE, KOS_FX_ONE, KOS_FX_INT(2)) != KOS_GFX_OK) { worst_rel = 1; break; }
        const double want = 1 / tan(fov * M_PI / 65536), rel = fabs(D(p.m[5]) - want) / want;
        if (rel > worst_rel) worst_rel = rel;
    }
    printf("     perspective scale worst relative error %.5f (fov 1..179 degrees)\n", worst_rel);
    CHECK("perspective: every field of view from 1 to 179 degrees accepted, scale within 0.3%", worst_rel < 0.003);
    CHECK("perspective rejects bad values and leaves the matrix untouched",
          kos_g3d_mat4_perspective(&a, 0, KOS_FX_ONE, KOS_FX_ONE, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(&a, KOS_G3D_DEG(1) - 1, KOS_FX_ONE, KOS_FX_ONE, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(&a, KOS_G3D_DEG(179) + 1, KOS_FX_ONE, KOS_FX_ONE, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(&a, KOS_G3D_DEG(60), 0, KOS_FX_ONE, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(&a, KOS_G3D_DEG(60), KOS_FX_ONE, 0, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(&a, KOS_G3D_DEG(60), KOS_FX_ONE, KOS_FX_INT(2), KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(&a, KOS_G3D_DEG(60), 1, KOS_FX_ONE, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          kos_g3d_mat4_perspective(NULL, KOS_G3D_DEG(60), KOS_FX_ONE, KOS_FX_ONE, KOS_FX_INT(2)) == KOS_GFX_E_INVALID &&
          memcmp(&a, &b, sizeof a) == 0);

    /* look_at: eye to the origin, target onto -Z, up stays up */
    kos_g3d_vec3_t eye = { FX(3), FX(2), FX(5) }, at = { FX(-1), FX(0.5), FX(-2) }, up = { 0, KOS_FX_ONE, 0 };
    kos_g3d_mat4_t v;
    kos_g3d_mat4_look_at(&v, &eye, &at, &up);
    double e[3], t[3];
    const double ev[3] = { 3, 2, 5 }, tv[3] = { -1, 0.5, -2 };
    for (int r = 0; r < 3; ++r) {
        e[r] = D(v.m[r * 4 + 3]); t[r] = D(v.m[r * 4 + 3]);
        for (int k = 0; k < 3; ++k) { e[r] += D(v.m[r * 4 + k]) * ev[k]; t[r] += D(v.m[r * 4 + k]) * tv[k]; }
    }
    const double dist = sqrt(16 + 2.25 + 49);
    CHECK("look_at: eye at the origin, target on -Z at its distance, up has +y",
          fabs(e[0]) < 1e-3 && fabs(e[1]) < 1e-3 && fabs(e[2]) < 1e-3 &&
          fabs(t[0]) < 1e-3 && fabs(t[1]) < 1e-3 && fabs(t[2] + dist) < 2e-3 && v.m[5] > 0);
    kos_g3d_mat4_look_at(&v, &eye, &eye, &up);
    kos_g3d_mat4_identity(&a);
    kos_g3d_vec3_t ahead = { FX(3), FX(7), FX(5) };
    kos_g3d_mat4_look_at(&b, &eye, &ahead, &up);                  /* looking straight up */
    CHECK("look_at: identity when eye == target or up is along the view",
          memcmp(&v, &a, sizeof a) == 0 && memcmp(&b, &a, sizeof a) == 0);
}

/* ------------------------------------------------------------------ pipeline */

/* A square of half-size 1 facing the camera at depth z, counter-clockwise */
static void square(kos_g3d_vertex_t* q, double cx, double cy, double z, uint32_t c) {
    q[0] = VX(cx - 1, cy - 1, z, c); q[1] = VX(cx + 1, cy - 1, z, c); q[2] = VX(cx + 1, cy + 1, z, c);
    q[3] = VX(cx - 1, cy - 1, z, c); q[4] = VX(cx + 1, cy + 1, z, c); q[5] = VX(cx - 1, cy + 1, z, c);
}

static void test_camera_perspective(void) {
    static Scene s;
    kos_g3d_vertex_t q[6];
    int x0, y0, x1, y1;

    /* fov 90, aspect 1: at depth 2 the square spans NDC -0.5..0.5, pixels 16..47 */
    scene_init(&s, 64, 64);
    square(q, 0, 0, -2, 0xFF0000);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    bbox(&s, &x0, &y0, &x1, &y1);
    CHECK("square at depth 2: exactly pixels 16..47 in x and y (1024)",
          drawn(&s) == 1024 && x0 == 16 && x1 == 47 && y0 == 16 && y1 == 47 && canary_intact(&s));
    save_ppm(&s, "pipe_square2");

    /* Twice as far: half the size, 24..39 */
    scene_init(&s, 64, 64);
    square(q, 0, 0, -4, 0xFF0000);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    bbox(&s, &x0, &y0, &x1, &y1);
    CHECK("perspective: twice as far, half the size (pixels 24..39, 256)",
          drawn(&s) == 256 && x0 == 24 && x1 == 39 && y0 == 24 && y1 == 39);

    /* Camera moved 0.5 right and 0.5 up: the square moves 8 px left and 8 down */
    scene_init(&s, 64, 64);
    set_camera(&s, 0.5, 0.5, 0, 0.5, 0.5, -1);
    square(q, 0, 0, -2, 0xFF0000);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    bbox(&s, &x0, &y0, &x1, &y1);
    CHECK("camera moved right and up: image moves left and down by 8 px",
          drawn(&s) == 1024 && x0 == 8 && x1 == 39 && y0 == 24 && y1 == 55);

    /* Model matrix: the square translated by (1, 0, 0) at depth 2 -> 16 px right */
    scene_init(&s, 64, 64);
    kos_g3d_mat4_t m;
    kos_g3d_mat4_translate(&m, KOS_FX_ONE, 0, 0);
    kos_g3d_set_model(&s.ctx, &m);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    bbox(&s, &x0, &y0, &x1, &y1);
    CHECK("model matrix moves the mesh: 16 px right (pixels 32..63)", drawn(&s) == 1024 && x0 == 32 && x1 == 63);

    /* Non-square target: aspect keeps squares square */
    scene_init(&s, 96, 48);
    kos_g3d_mat4_t p;
    kos_g3d_mat4_perspective(&p, KOS_G3D_DEG(90), KOS_FX_RATIO(96, 48), KOS_FX(0.5), KOS_FX_INT(100));
    kos_g3d_set_projection(&s.ctx, &p);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    bbox(&s, &x0, &y0, &x1, &y1);
    CHECK("96x48 target with its aspect: the square is 24x24 px, centred",
          drawn(&s) == 576 && x0 == 36 && x1 == 59 && y0 == 12 && y1 == 35);

    /* A cube (indexed mesh) seen from a corner, turning: matches the reference */
    static const kos_g3d_vertex_t cube_v[8] = {
        { FX(-1), FX(-1), FX(-1), 0, 0, 0xFF0000 }, { FX(1), FX(-1), FX(-1), 0, 0, 0x00FF00 },
        { FX(1), FX(1), FX(-1), 0, 0, 0x0000FF },   { FX(-1), FX(1), FX(-1), 0, 0, 0xFFFF00 },
        { FX(-1), FX(-1), FX(1), 0, 0, 0xFF00FF },  { FX(1), FX(-1), FX(1), 0, 0, 0x00FFFF },
        { FX(1), FX(1), FX(1), 0, 0, 0xFFFFFF },    { FX(-1), FX(1), FX(1), 0, 0, 0x808080 },
    };
    static const uint16_t cube_i[36] = {    /* counter-clockwise seen from outside */
        0, 3, 2, 0, 2, 1,   4, 5, 6, 4, 6, 7,   0, 4, 7, 0, 7, 3,
        1, 2, 6, 1, 6, 5,   3, 7, 6, 3, 6, 2,   0, 1, 5, 0, 5, 4,
    };
    kos_g3d_vertex_t tris[36];
    for (int i = 0; i < 36; ++i) tris[i] = cube_v[cube_i[i]];
    Cmp total = { 0, 0, 0 };
    int faces_ok = 1;
    for (int step = 0; step < 8; ++step) {
        scene_init(&s, 80, 60);
        set_camera(&s, 2.5, 2.0, 4.0, 0, 0, 0);
        kos_g3d_mat4_rotate_y(&m, step * KOS_G3D_DEG(11));
        kos_g3d_set_model(&s.ctx, &m);
        kos_g3d_draw_indexed(&s.ctx, cube_v, 8, cube_i, 36);
        const uint32_t tri_count = s.ctx.stats_triangles;
        /* From outside a convex mesh, at most three faces (6 triangles) face the camera */
        faces_ok &= tri_count >= 2 && tri_count <= 6;
        if (step == 3) save_ppm(&s, "pipe_cube");
        const Cmp c = compare_tris(&s, tris, 36, "cube");
        total.bad += c.bad; total.near_edge += c.near_edge;
    }
    printf("     cube: %d pixels off the reference, %d within %.2f px of an edge\n", total.bad, total.near_edge, EDGE_TOL);
    CHECK("turning cube (indexed): back faces culled, every pixel matches the reference", faces_ok && total.bad == 0);

    /* draw_indexed gives the same image as the same triangles unindexed */
    static Scene s2;
    scene_init(&s, 80, 60);
    scene_init(&s2, 80, 60);
    set_camera(&s, 2.5, 2.0, 4.0, 0, 0, 0);
    set_camera(&s2, 2.5, 2.0, 4.0, 0, 0, 0);
    kos_g3d_draw_indexed(&s.ctx, cube_v, 8, cube_i, 36);
    kos_g3d_draw_triangles(&s2.ctx, tris, 36);
    CHECK("draw_indexed and draw_triangles draw the same pixels", memcmp(s.mem, s2.mem, sizeof s.mem) == 0);
}

static void test_near_plane(void) {
    static Scene s;
    /* A floor from behind the camera to far ahead: crosses the near plane
       and the sides. Only the lower half of the screen may be drawn. */
    kos_g3d_vertex_t floor_[6] = {
        VX(-10, -1, 5, 0x40C040), VX(10, -1, 5, 0x40C040), VX(10, -1, -60, 0x206020),
        VX(-10, -1, 5, 0x40C040), VX(10, -1, -60, 0x206020), VX(-10, -1, -60, 0x206020),
    };
    scene_init(&s, 64, 48);
    kos_g3d_draw_triangles(&s.ctx, floor_, 6);
    int x0, y0, x1, y1;
    bbox(&s, &x0, &y0, &x1, &y1);
    save_ppm(&s, "pipe_floor");
    CHECK("floor crossing the near plane: drawn below the horizon only, to the bottom edge",
          drawn(&s) > 0 && y0 >= 24 && y1 == 47 && x0 == 0 && x1 == 63 && canary_intact(&s));
    const Cmp fc = compare_tris(&s, floor_, 6, "floor");
    CHECK("floor matches the reference", fc.bad == 0);

    /* A triangle passing through the camera plane, the camera stepping
       forward through it: every frame matches the reference (no jumps), and
       the pixel count changes smoothly */
    const kos_g3d_vertex_t tri[3] = { VX(-1.5, -1, -1, 0xFF8000), VX(1.5, -0.5, -1, 0xFF8000), VX(0.2, 1.2, 3, 0xFF8000) };
    int bad = 0, near_edge = 0, steps_drawn = 0;
    uint32_t prev = 0, max_jump = 0;
    for (int step = 0; step <= 160; ++step) {
        scene_init(&s, 64, 48);
        kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_NONE);
        const double z = 4.0 - step * 0.025;                 /* camera z from 4 to 0 */
        set_camera(&s, 0, 0, z, 0, 0, z - 1);
        const Cmp r = compare_tris(&s, tri, 3, "crossing");
        bad += r.bad; near_edge += r.near_edge;
        const uint32_t n = (uint32_t)r.pixels;
        if (n) ++steps_drawn;
        if (step && (n > prev ? n - prev : prev - n) > max_jump) max_jump = n > prev ? n - prev : prev - n;
        prev = n;
    }
    printf("     camera through a triangle: %d steps drawn, largest change %u px of %u, %d edge pixels\n",
           steps_drawn, max_jump, 64 * 48, near_edge);
    CHECK("camera stepping through a triangle: every frame matches the reference", bad == 0 && steps_drawn > 100);
    CHECK("camera stepping through a triangle: no jump over 4% of the screen between steps", max_jump < 64 * 48 / 25);

    /* Corner attributes at the cut: colour interpolated where the edge
       crosses the near plane */
    g3d_cvert_t a = { 0, 0, KOS_FX_ONE, KOS_FX_INT(2), { 0, 0, 0 }, 0, 0 };
    g3d_cvert_t b = { 0, 0, -KOS_FX_INT(3), KOS_FX_INT(2), { KOS_FX_INT(200), 0, 0 }, 0, 0 };   /* z = -3: behind */
    g3d_cvert_t c = { KOS_FX_ONE, KOS_FX_ONE, KOS_FX_ONE, KOS_FX_INT(2), { 0, 0, 0 }, 0, 0 };
    g3d_rvert_t out[G3D_MAX_POLY];
    const uint32_t n = g3d_clip_project(&a, &b, &c, 64, 64, out);
    int found = 0;
    for (uint32_t i = 0; i < n; ++i)              /* the cut on a-b is 1/4 of the way: red 50 */
        if (out[i].x == 32 * 256 && out[i].y == 32 * 256 && abs(out[i].a[0] - KOS_FX_INT(50)) <= 2) found = 1;
    CHECK("clipped corner: attributes interpolated at the crossing point", n == 4 && found);
}

static void test_outside(void) {
    static Scene s;
    static const struct { const char* name; double v[9]; } cases[] = {
        { "behind",        { -1, -1, 3,   1, -1, 3,   0, 1, 3 } },
        { "behind, would project on screen if divided", { -1, -1, 2,   1, -1, 2,   0, 1, 2 } },
        { "beyond far",    { -1, -1, -150, 1, -1, -150, 0, 1, -150 } },
        { "left",          { -30, -1, -5, -20, -1, -5, -25, 1, -5 } },
        { "right",         { 20, -1, -5,  30, -1, -5,  25, 1, -5 } },
        { "above",         { -1, 20, -5,  1, 20, -5,   0, 30, -5 } },
        { "below",         { -1, -30, -5, 1, -30, -5,  0, -20, -5 } },
        { "between near and camera", { -1, -1, -0.25, 1, -1, -0.25, 0, 1, -0.25 } },
        { "around the outside corners", { -30, 25, -5, -25, 30, -5, -35, 35, -5 } },
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        scene_init(&s, 48, 48);
        kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_NONE);
        const double* d = cases[i].v;
        kos_g3d_vertex_t t[3] = { VX(d[0], d[1], d[2], 0xFFFFFF), VX(d[3], d[4], d[5], 0xFFFFFF), VX(d[6], d[7], d[8], 0xFFFFFF) };
        kos_g3d_draw_triangles(&s.ctx, t, 3);
        if (drawn(&s) || s.ctx.stats_triangles || !canary_intact(&s)) {
            printf("     outside '%s': %u pixels, %u triangles rasterized\n", cases[i].name, drawn(&s), s.ctx.stats_triangles);
            ok = 0;
        }
    }
    CHECK("geometry outside the view (behind, past far, each side) paints nothing", ok);

    /* A huge triangle around the camera covers the screen exactly once */
    scene_init(&s, 48, 48);
    kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_NONE);
    kos_g3d_vertex_t big[3] = { VX(-20000, -20000, -5, 0xFFFFFF), VX(20000, -20000, -5, 0xFFFFFF), VX(0, 20000, -5, 0xFFFFFF) };
    kos_g3d_draw_triangles(&s.ctx, big, 3);
    CHECK("huge triangle: the whole target, nothing outside it", drawn(&s) == 48 * 48 && canary_intact(&s));
}

/* Coverage of each pixel by a set of triangles drawn one by one */
static void test_shared_edges(void) {
    static Scene s;
    static uint8_t counts[MAXW * MAXH];
    /* A quad tilted and cut by the near plane and three sides, split in two,
       and a fan of 8 triangles around a vertex behind the camera, all in the
       plane z = -2 + y / 2, which fills the whole view */
    kos_g3d_vertex_t v[30];
    int nv = 0;
    v[nv++] = VX(-4, -2, 1.5, 1); v[nv++] = VX(5, -1.5, -6, 1); v[nv++] = VX(3, 3, -3, 1);
    v[nv++] = VX(-4, -2, 1.5, 1); v[nv++] = VX(3, 3, -3, 1);    v[nv++] = VX(-6, 2, 0.5, 1);
    const double cx = 0.3, cy = 6, cz = 1.0, e2 = 1 / sqrt(1.25);   /* (0, 1, 0.5) normalised */
    for (int k = 0; k < 8; ++k) {
        const double a0 = k * M_PI / 4, a1 = (k + 1) * M_PI / 4, R = 40;
        v[nv++] = VX(cx, cy, cz, 1);
        v[nv++] = VX(cx + R * cos(a0), cy + R * sin(a0) * e2, cz + R * sin(a0) * e2 * 0.5, 1);
        v[nv++] = VX(cx + R * cos(a1), cy + R * sin(a1) * e2, cz + R * sin(a1) * e2 * 0.5, 1);
    }
    for (int set = 0; set < 2; ++set) {
        const int first = set ? 6 : 0, count = set ? 24 : 6;
        memset(counts, 0, sizeof counts);
        for (int t = first; t < first + count; t += 3) {
            scene_init(&s, 64, 48);
            kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_NONE);
            kos_g3d_draw_triangles(&s.ctx, &v[t], 3);
            for (uint32_t y = 0; y < 48; ++y)
                for (uint32_t x = 0; x < 64; ++x) counts[y * 64 + x] += px(&s, x, y) != BG;
        }
        int twice = 0, any = 0;
        for (int i = 0; i < 64 * 48; ++i) { twice += counts[i] > 1; any += counts[i] > 0; }
        int gaps = 0;
        if (set == 1) for (int i = 0; i < 64 * 48; ++i) gaps += counts[i] == 0;   /* the fan covers the screen */
        if (twice || gaps) printf("     shared edges set %d: %d drawn twice, %d gaps (%d covered)\n", set, twice, gaps, any);
        CHECK(set ? "fan around a point behind the camera: clipped edges meet, no pixel twice, no gap"
                  : "quad cut by near and side planes: no pixel drawn twice along the diagonal",
              twice == 0 && gaps == 0 && any > 0);
    }
}

static void test_cull_and_errors(void) {
    static Scene s;
    kos_g3d_vertex_t q[6];
    square(q, 0, 0, -2, 0xFFFFFF);
    kos_g3d_vertex_t rev[6] = { q[0], q[2], q[1], q[3], q[5], q[4] };
    uint32_t n[6];
    const uint32_t modes[3] = { KOS_G3D_CULL_BACK, KOS_G3D_CULL_NONE, KOS_G3D_CULL_FRONT };
    for (int m = 0; m < 3; ++m)
        for (int w = 0; w < 2; ++w) {
            scene_init(&s, 64, 64);
            kos_g3d_set_cull(&s.ctx, modes[m]);
            kos_g3d_draw_triangles(&s.ctx, w ? rev : q, 6);
            n[m * 2 + w] = drawn(&s);
        }
    CHECK("culling: back culls clockwise, front culls counter-clockwise, none draws both",
          n[0] == 1024 && n[1] == 0 && n[2] == 1024 && n[3] == 1024 && n[4] == 0 && n[5] == 1024);

    scene_init(&s, 64, 64);
    const uint16_t good[6] = { 0, 1, 2, 3, 4, 5 }, bad[6] = { 0, 1, 2, 3, 4, 6 };
    kos_g3d_context_t blank;
    memset(&blank, 0, sizeof blank);
    const int errors_ok =
        kos_g3d_draw_triangles(&s.ctx, q, 5) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_triangles(&s.ctx, q, 65536 + 2) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_triangles(&s.ctx, NULL, 3) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_triangles(&blank, q, 3) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_triangles(NULL, q, 3) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_indexed(&s.ctx, q, 6, bad, 6) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_indexed(&s.ctx, q, 6, good, 4) == KOS_GFX_E_INVALID &&
        kos_g3d_draw_indexed(&s.ctx, q, 6, NULL, 3) == KOS_GFX_E_INVALID &&
        kos_g3d_set_cull(&s.ctx, 3) == KOS_GFX_E_UNSUPPORTED &&
        kos_g3d_draw_triangles(&s.ctx, q, 0) == KOS_GFX_OK;
    CHECK("bad draw calls fail with KOS_GFX_E_INVALID and draw nothing (bad index checked first)",
          errors_ok && drawn(&s) == 0 && s.ctx.stats_triangles == 0);
}

/* ------------------------------------------------------------------ fuzz */

static uint32_t g_rng = 12345;
static double rnd(double lo, double hi) {
    g_rng = g_rng * 1103515245u + 12345u;
    return lo + (hi - lo) * ((g_rng >> 8) & 0xFFFF) / 65535.0;
}

static void test_fuzz(void) {
    static Scene s;
    /* Random triangles around a random camera, some behind it */
    Cmp total = { 0, 0, 0 };
    for (int i = 0; i < 400; ++i) {
        scene_init(&s, 48, 36);
        kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_NONE);
        set_camera(&s, rnd(-3, 3), rnd(-3, 3), rnd(-3, 3), rnd(-3, 3), rnd(-3, 3), rnd(-8, -4));
        kos_g3d_vertex_t t[3];
        for (int k = 0; k < 3; ++k) t[k] = VX(rnd(-12, 12), rnd(-12, 12), rnd(-20, 6), 0xFFFFFF);
        const Cmp c = compare_tris(&s, t, 3, "fuzz");
        total.bad += c.bad; total.near_edge += c.near_edge; total.pixels += c.pixels;
    }
    printf("     fuzz: %d pixels drawn, %d off the reference, %d within %.2f px of an edge\n",
           total.pixels, total.bad, total.near_edge, EDGE_TOL);
    CHECK("400 random triangles and cameras match the reference, nothing outside the target", total.bad == 0 && total.pixels > 0);

    /* Clip-space triangles with extreme values: the projected corners stay
       inside the agreed domain, the polygon is at most G3D_MAX_POLY */
    int domain_ok = 1, polys = 0;
    for (int i = 0; i < 200000; ++i) {
        g3d_cvert_t c[3];
        for (int k = 0; k < 3; ++k) {
            const int big = (i % 3) == 0;
            int32_t* f[4] = { &c[k].x, &c[k].y, &c[k].z, &c[k].w };
            for (int j = 0; j < 4; ++j) {
                g_rng = g_rng * 1103515245u + 12345u;
                *f[j] = big ? (int32_t)(g_rng ^ (g_rng << 13)) : (int32_t)((int32_t)(g_rng >> 8) % (8 << 16));
            }
            for (int j = 0; j < G3D_NATTR; ++j) c[k].a[j] = 0;
            c[k].u = c[k].v = 0;
        }
        g3d_rvert_t out[G3D_MAX_POLY];
        const uint32_t w = 1 + (uint32_t)(i % 1024), h = 1 + (uint32_t)((i * 7) % 1024);
        const uint32_t n = g3d_clip_project(&c[0], &c[1], &c[2], w, h, out);
        if (n) ++polys;
        if (n > G3D_MAX_POLY || n == 1 || n == 2) domain_ok = 0;
        for (uint32_t k = 0; k < n; ++k)
            if (out[k].x < 0 || out[k].x > (int32_t)w * 256 || out[k].y < 0 || out[k].y > (int32_t)h * 256) domain_ok = 0;
    }
    printf("     clip domain: %d of 200000 random clip-space triangles visible\n", polys);
    CHECK("random clip-space triangles, extreme values included: corners within 0..w*256, 0..h*256", domain_ok && polys > 0);
}

static void test_golden(void) {
    static Scene s;
    scene_init(&s, 96, 72);
    set_camera(&s, 3, 2.5, 5, 0, 0, 0);
    kos_g3d_vertex_t q[6];
    square(q, 0, 0, 1, 0xFF4040);
    kos_g3d_vertex_t tri[3] = { VX(-3, -1, -3, 0x40FF40), VX(3, -1, -3, 0x4040FF), VX(0, 3, -3, 0xFFFF40) };
    kos_g3d_vertex_t floor_[6] = {
        VX(-8, -1.2, 9, 0x303060), VX(8, -1.2, 9, 0x303060), VX(8, -1.2, -9, 0x6060C0),
        VX(-8, -1.2, 9, 0x303060), VX(8, -1.2, -9, 0x6060C0), VX(-8, -1.2, -9, 0x6060C0),
    };
    kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_NONE);
    kos_g3d_draw_triangles(&s.ctx, floor_, 6);
    kos_g3d_draw_triangles(&s.ctx, tri, 3);
    kos_g3d_set_cull(&s.ctx, KOS_G3D_CULL_BACK);
    kos_g3d_mat4_t m;
    kos_g3d_mat4_rotate_y(&m, KOS_G3D_DEG(25));
    kos_g3d_set_model(&s.ctx, &m);
    kos_g3d_draw_triangles(&s.ctx, q, 6);
    uint32_t hsh = 2166136261u;
    for (uint32_t y = 0; y < 72; ++y)
        for (uint32_t x = 0; x < 96; ++x) { hsh ^= px(&s, x, y); hsh *= 16777619u; }
    save_ppm(&s, "pipe_golden");
    printf("     golden scene hash %08x\n", hsh);
    CHECK("golden 3D scene hash unchanged", hsh == 0x449c781bu);
}

int main(void) {
    test_math();
    test_camera_perspective();
    test_near_plane();
    test_outside();
    test_shared_edges();
    test_cull_and_errors();
    test_fuzz();
    test_golden();
    printf("gfx3d pipeline tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
