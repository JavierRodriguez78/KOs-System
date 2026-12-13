/* Tests of the libgfx3d triangle rasterizer, run on the build machine (no
 * QEMU, no window): `cmake --build <build> --target gfx3d_tests`.
 *
 * Every case draws into a buffer in memory and checks the pixels. The main
 * oracle is a reference rasterizer written independently below (doubles,
 * no incremental stepping) that applies the documented rules: a pixel is
 * covered when its centre is inside the triangle, centres on an edge count
 * for top and left edges only, zero-area triangles draw nothing. Colours are
 * compared with exact barycentric interpolation, within one level.
 *
 * Set G3D_TEST_PPM=dir to also write the images as .ppm files. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "g3d_internal.h"

static int g_pass, g_fail;

#define CHECK(name, cond) do { if (cond) { ++g_pass; printf("PASS %s\n", name); } \
                               else { ++g_fail; printf("FAIL %s (%s:%d)\n", name, __FILE__, __LINE__); } } while (0)

/* ------------------------------------------------------------------ images */

#define MAXW 64
#define MAXH 64
#define GUARD 4                              /* canary pixels around the target */
#define CANARY 0xDEADBEEFu
#define BG 0x00111111u

typedef struct {
    uint32_t mem[(MAXH + 2 * GUARD) * (MAXW + 2 * GUARD + 3)];
    uint32_t pitch;                          /* pixels per row of mem */
    g3d_raster_target_t t;
} Image;

/* A width x height target inside a canary frame, rows padded by `pad` pixels */
static void image_init(Image* im, uint32_t w, uint32_t h, uint32_t pad) {
    im->pitch = w + pad + 2 * GUARD;
    for (size_t i = 0; i < sizeof im->mem / 4; ++i) im->mem[i] = CANARY;
    im->t.pixels = im->mem + GUARD * im->pitch + GUARD;
    im->t.width = w;
    im->t.height = h;
    im->t.stride = im->pitch * 4;
    im->t.depth = NULL;                      /* depth is tested in test_depth.c */
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) im->t.pixels[y * im->pitch + x] = BG;
}

static uint32_t px(const Image* im, uint32_t x, uint32_t y) { return im->t.pixels[y * im->pitch + x]; }

/* Every word outside the width x height area (frame and row padding) is untouched */
static int canary_intact(const Image* im) {
    const uint32_t rows = im->t.height + 2 * GUARD;
    for (uint32_t r = 0; r < rows; ++r)
        for (uint32_t c = 0; c < im->pitch; ++c) {
            const int inside = r >= GUARD && r < GUARD + im->t.height && c >= GUARD && c < GUARD + im->t.width;
            if (!inside && im->mem[r * im->pitch + c] != CANARY) return 0;
        }
    return 1;
}

static void save_ppm(const Image* im, const char* name) {
    const char* dir = getenv("G3D_TEST_PPM");
    if (!dir) return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "P6 %u %u 255\n", im->t.width, im->t.height);
    for (uint32_t y = 0; y < im->t.height; ++y)
        for (uint32_t x = 0; x < im->t.width; ++x) {
            const uint32_t c = px(im, x, y);
            fputc((int)((c >> 16) & 255), f); fputc((int)((c >> 8) & 255), f); fputc((int)(c & 255), f);
        }
    fclose(f);
}

/* ------------------------------------------------------------------ vertices */

/* Corner at (x, y) pixels (doubles converted to 24.8, exactly representable
   values only) with colour c */
static g3d_rvert_t V(double x, double y, uint32_t c) {
    g3d_rvert_t v;
    v.x = (int32_t)(x * 256.0);
    v.y = (int32_t)(y * 256.0);
    v.z = 0;
    v.a[G3D_ATTR_R] = (int32_t)((c >> 16) & 255) << 16;
    v.a[G3D_ATTR_G] = (int32_t)((c >> 8) & 255) << 16;
    v.a[G3D_ATTR_B] = (int32_t)(c & 255) << 16;
    return v;
}

static uint32_t draw(Image* im, g3d_rvert_t a, g3d_rvert_t b, g3d_rvert_t c) {
    return g3d_raster_triangle(&im->t, &a, &b, &c);
}

/* ------------------------------------------------------------------ reference */

static double orient(double ax, double ay, double bx, double by, double cx, double cy) {
    return (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
}

/* Is the centre of pixel (x, y) covered by the triangle? Also returns the
   barycentric weights. Written from the documented rules, not from the
   library's code. */
static int ref_covers(const g3d_rvert_t* p0, const g3d_rvert_t* p1, const g3d_rvert_t* p2,
                      uint32_t x, uint32_t y, double w[3]) {
    double X[3] = { p0->x / 256.0, p1->x / 256.0, p2->x / 256.0 };
    double Y[3] = { p0->y / 256.0, p1->y / 256.0, p2->y / 256.0 };
    double area = orient(X[0], Y[0], X[1], Y[1], X[2], Y[2]);
    if (area == 0) return 0;
    int order[3] = { 0, 1, 2 };
    if (area < 0) { order[1] = 2; order[2] = 1; area = -area; }   /* clockwise on screen */
    const double cx = x + 0.5, cy = y + 0.5;
    for (int e = 0; e < 3; ++e) {
        const int a = order[(e + 1) % 3], b = order[(e + 2) % 3], opp = order[e];
        const double d = orient(X[a], Y[a], X[b], Y[b], cx, cy);
        const double dx = X[b] - X[a], dy = Y[b] - Y[a];
        const int top = dy == 0 && dx > 0, left = dy < 0;
        if (d < 0 || (d == 0 && !(top || left))) return 0;
        w[opp] = d / area;
    }
    return 1;
}

static uint32_t ref_color(const g3d_rvert_t* p[3], const double w[3]) {
    uint32_t c = 0;
    for (int k = 0; k < 3; ++k) {
        double v = 0;
        for (int i = 0; i < 3; ++i) v += w[i] * (p[i]->a[k] / 65536.0);
        int iv = (int)(v + 0.5);
        if (iv < 0) iv = 0;
        if (iv > 255) iv = 255;
        c |= (uint32_t)iv << (16 - 8 * k);
    }
    return c;
}

static int close_color(uint32_t a, uint32_t b) {
    for (int s = 0; s < 24; s += 8) {
        const int d = (int)((a >> s) & 255) - (int)((b >> s) & 255);
        if (d < -1 || d > 1) return 0;
    }
    return 1;
}

/* Draw the triangle and compare every pixel with the reference: coverage
   exactly, colour within one level. Returns the number of mismatches. */
static int compare_with_reference(const char* name, uint32_t w, uint32_t h, g3d_rvert_t a, g3d_rvert_t b, g3d_rvert_t c) {
    Image im;
    image_init(&im, w, h, 3);
    const uint32_t n = draw(&im, a, b, c);
    const g3d_rvert_t* p[3] = { &a, &b, &c };
    int bad = 0;
    uint32_t expect_n = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            double wt[3];
            const int cov = ref_covers(&a, &b, &c, x, y, wt);
            expect_n += (uint32_t)cov;
            const uint32_t got = px(&im, x, y);
            if (cov ? !close_color(got, ref_color(p, wt)) : got != BG) {
                if (bad < 4) printf("     %s: pixel (%u,%u) got %06x, want %s\n", name, x, y, got,
                                    cov ? "triangle colour" : "background");
                ++bad;
            }
        }
    if (n != expect_n) { printf("     %s: wrote %u pixels, reference covers %u\n", name, n, expect_n); ++bad; }
    if (!canary_intact(&im)) { printf("     %s: wrote outside the target\n", name); ++bad; }
    save_ppm(&im, name);
    return bad;
}

/* ------------------------------------------------------------------ cases */

static void test_interior(void) {
    Image im;
    image_init(&im, 16, 16, 0);
    /* Right triangle with corners on pixel corners: (0,0) (8,0) (0,8). Centres
       (x+.5, y+.5) with x+y+1 < 8 are inside; x+y+1 == 8 lies on the
       hypotenuse, a right edge: excluded. So x + y <= 6: 28 pixels. */
    const uint32_t n = draw(&im, V(0, 0, 0xFF0000), V(8, 0, 0xFF0000), V(0, 8, 0xFF0000));
    int ok = n == 28;
    for (uint32_t y = 0; y < 16; ++y)
        for (uint32_t x = 0; x < 16; ++x)
            ok &= px(&im, x, y) == ((x + y <= 6) ? 0xFF0000u : BG);
    CHECK("solid triangle: 28 pixels of exactly its colour, nothing else", ok && canary_intact(&im));
    save_ppm(&im, "interior");

    CHECK("random-ish triangles match the reference pixel for pixel",
          compare_with_reference("ref1", 40, 30, V(3.25, 2.5, 0xFF0000), V(37.75, 9.125, 0x00FF00), V(12.5, 27.875, 0x0000FF)) == 0 &&
          compare_with_reference("ref2", 40, 30, V(20.5, 1, 0x123456), V(39.5, 29, 0xABCDEF), V(0.5, 15.5, 0x808080)) == 0 &&
          compare_with_reference("ref3", 33, 17, V(1.0 / 256, 0.5, 0xFFFFFF), V(32.99609375, 8.5, 0), V(16.5, 16.99609375, 0x7F007F)) == 0);
    CHECK("long thin triangle matches the reference",
          compare_with_reference("sliver", 64, 16, V(0.5, 1.25, 0xFF8000), V(63.5, 2.0, 0xFF8000), V(0.5, 1.75, 0xFF8000)) == 0);
}

static void test_colour(void) {
    Image im;
    image_init(&im, 32, 32, 0);
    draw(&im, V(0, 0, 0xFF0000), V(32, 0, 0x00FF00), V(0, 32, 0x0000FF));
    const uint32_t c00 = px(&im, 0, 0), c30 = px(&im, 30, 0), c03 = px(&im, 0, 30);
    CHECK("colours: each corner's pixel is close to its colour",
          ((c00 >> 16) & 255) > 240 && ((c30 >> 8) & 255) > 220 && (c03 & 255) > 220);
    CHECK("colours: interpolation matches the reference",
          compare_with_reference("gradient", 32, 32, V(0, 0, 0xFF0000), V(32, 0, 0x00FF00), V(0, 32, 0x0000FF)) == 0);
    save_ppm(&im, "colour");
}

/* Coverage counts: draw each triangle into its own image and add up */
static void count_coverage(uint32_t w, uint32_t h, const g3d_rvert_t* tris, int ntris, uint8_t* counts) {
    memset(counts, 0, (size_t)w * (size_t)h);
    for (int t = 0; t < ntris; ++t) {
        Image im;
        image_init(&im, w, h, 0);
        g3d_raster_triangle(&im.t, &tris[3 * t], &tris[3 * t + 1], &tris[3 * t + 2]);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) counts[y * w + x] += px(&im, x, y) != BG;
    }
}

static void test_shared_edges(void) {
    uint8_t counts[MAXW * MAXH];
    /* A quad bigger than the target, split along a diagonal: every pixel once */
    g3d_rvert_t quad[6] = {
        V(-3.5, -2.25, 0xFF0000), V(40.75, -2.25, 0xFF0000), V(40.75, 35.5, 0xFF0000),
        V(-3.5, -2.25, 0x00FF00), V(40.75, 35.5, 0x00FF00), V(-3.5, 35.5, 0x00FF00),
    };
    count_coverage(32, 32, quad, 2, counts);
    int once = 1;
    for (int i = 0; i < 32 * 32; ++i) once &= counts[i] == 1;
    CHECK("shared diagonal: every pixel drawn exactly once", once);

    /* A fan of 24 triangles around a centre off the pixel grid, the outer
       corners outside the target: again every pixel exactly once */
    g3d_rvert_t fan[24 * 3];
    const double cx = 20.37109375, cy = 13.62890625;    /* multiples of 1/256 */
    static const double ox[24] = { -9,  0,  9, 18, 27, 36, 45, 54, 63, 72, 72, 72,
                                   72, 72, 63, 54, 45, 36, 27, 18,  9,  0, -9, -9 };
    static const double oy[24] = { -9, -9, -9, -9, -9, -9, -9, -9, -9, -9,  0, 12,
                                   41, 41, 41, 41, 41, 41, 41, 41, 41, 41, 41, 12 };
    for (int k = 0; k < 24; ++k) {
        fan[3 * k] = V(cx, cy, 0x000000 + (uint32_t)k);
        fan[3 * k + 1] = V(ox[k], oy[k], 0xFFFFFF);
        fan[3 * k + 2] = V(ox[(k + 1) % 24], oy[(k + 1) % 24], 0xFFFFFF);
    }
    count_coverage(64, 32, fan, 24, counts);
    once = 1;
    int twice = 0, gaps = 0;
    for (int i = 0; i < 64 * 32; ++i) { once &= counts[i] == 1; twice += counts[i] > 1; gaps += counts[i] == 0; }
    if (!once) printf("     fan: %d pixels drawn twice, %d never\n", twice, gaps);
    CHECK("fan of 24 triangles: no pixel drawn twice, no gap", once);

    /* Edges through pixel centres exactly: a vertical and a horizontal split */
    g3d_rvert_t split[12] = {
        V(-1, -1, 1), V(8.5, -1, 1), V(8.5, 17, 1),  V(-1, -1, 1), V(8.5, 17, 1), V(-1, 17, 1),
        V(8.5, -1, 1), V(17, -1, 1), V(17, 17, 1),   V(8.5, -1, 1), V(17, 17, 1), V(8.5, 17, 1),
    };
    count_coverage(16, 16, split, 4, counts);
    once = 1;
    for (int i = 0; i < 16 * 16; ++i) once &= counts[i] == 1;
    CHECK("edges through pixel centres: each centre belongs to exactly one side", once);
}

static void test_outside(void) {
    static const struct { const char* name; double x[3], y[3]; } cases[] = {
        { "left",  { -30, -10, -20 }, { 2, 2, 10 } },
        { "right", { 40, 60, 50 },    { 2, 2, 10 } },
        { "above", { 2, 12, 7 },      { -30, -30, -10 } },
        { "below", { 2, 12, 7 },      { 40, 40, 60 } },
        { "far",   { -30000, -29000, -29500 }, { -30000, -30000, -29000 } },
        { "edge only", { 16, 20, 18 }, { 0, 0, 8 } },          /* touches x = 16, the right border */
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        Image im;
        image_init(&im, 16, 16, 2);
        const uint32_t n = draw(&im, V(cases[i].x[0], cases[i].y[0], 0xFF00FF),
                                     V(cases[i].x[1], cases[i].y[1], 0xFF00FF),
                                     V(cases[i].x[2], cases[i].y[2], 0xFF00FF));
        int same = 1;
        for (uint32_t y = 0; y < 16; ++y) for (uint32_t x = 0; x < 16; ++x) same &= px(&im, x, y) == BG;
        if (n || !same || !canary_intact(&im)) { printf("     outside %s: wrote %u\n", cases[i].name, n); ok = 0; }
    }
    CHECK("triangles outside the target write nothing", ok);

    /* Huge triangle covering the target and far beyond: exactly the target */
    Image im;
    image_init(&im, 16, 16, 2);
    const uint32_t n = draw(&im, V(-20000, -20000, 0x00FFFF), V(30000, -20000, 0x00FFFF), V(-20000, 30000, 0x00FFFF));
    int full = 1;
    for (uint32_t y = 0; y < 16; ++y) for (uint32_t x = 0; x < 16; ++x) full &= px(&im, x, y) == 0x00FFFFu;
    CHECK("huge triangle: fills the target, nothing outside it or in row padding",
          n == 256 && full && canary_intact(&im));

    CHECK("partly outside: matches the reference, stays inside",
          compare_with_reference("partial", 24, 20, V(-10.5, 5.25, 0xFF0000), V(30.75, -6.5, 0x00FF00), V(12.0, 40.125, 0x0000FF)) == 0);
}

static void test_zero_area(void) {
    static const double tri[][6] = {
        { 2, 2, 10, 10, 6, 6 },          /* collinear, diagonal */
        { 1, 5, 14, 5, 8, 5 },           /* collinear, horizontal */
        { 7, 1, 7, 14, 7, 9 },           /* collinear, vertical */
        { 5.5, 5.5, 5.5, 5.5, 5.5, 5.5 },/* one point */
        { 3, 3, 3, 3, 12, 9 },           /* two corners equal */
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof tri / sizeof tri[0]; ++i) {
        Image im;
        image_init(&im, 16, 16, 1);
        const uint32_t n = draw(&im, V(tri[i][0], tri[i][1], 0xFFFFFF), V(tri[i][2], tri[i][3], 0xFFFFFF),
                                     V(tri[i][4], tri[i][5], 0xFFFFFF));
        int same = 1;
        for (uint32_t y = 0; y < 16; ++y) for (uint32_t x = 0; x < 16; ++x) same &= px(&im, x, y) == BG;
        ok &= n == 0 && same && canary_intact(&im);
    }
    CHECK("zero-area triangles draw nothing", ok);
}

static void test_winding(void) {
    Image a, b;
    image_init(&a, 24, 24, 0);
    image_init(&b, 24, 24, 0);
    const g3d_rvert_t p = V(2.25, 3.5, 0xFF0000), q = V(21.5, 6.75, 0x00FF00), r = V(9.125, 22.0, 0x0000FF);
    draw(&a, p, q, r);
    draw(&b, p, r, q);
    CHECK("both windings draw the same pixels", memcmp(a.mem, b.mem, sizeof a.mem) == 0);
}

static void test_div64(void) {
    static const int64_t n[] = { 0, 1, -1, 7, -7, 1000000007LL, -1000000007LL, 0x7FFFFFFFFFFFLL, -0x123456789ABCLL };
    static const int64_t d[] = { 1, -1, 2, 3, -3, 65536, 1000, -77777, 0x7FFFFFFFLL };
    int ok = 1;
    for (size_t i = 0; i < sizeof n / sizeof n[0]; ++i)
        for (size_t j = 0; j < sizeof d / sizeof d[0]; ++j)
            ok &= g3d_div64(n[i], d[j]) == n[i] / d[j];
    CHECK("64-bit division without libgcc matches C division", ok);
}

/* A fixed scene: its pixels must never change unexpectedly */
static void test_golden(void) {
    Image im;
    image_init(&im, 64, 48, 0);
    draw(&im, V(4.5, 3.25, 0xFF2020), V(60.125, 10.5, 0x20FF20), V(20.75, 44.875, 0x2020FF));
    draw(&im, V(60.125, 10.5, 0xFFFF00), V(62.0, 46.0, 0x00FFFF), V(20.75, 44.875, 0xFF00FF));
    draw(&im, V(30, 2, 0xFFFFFF), V(34, 2, 0xFFFFFF), V(32, 30, 0x000000));
    uint32_t h = 2166136261u;                         /* FNV-1a over the pixels */
    for (uint32_t y = 0; y < 48; ++y)
        for (uint32_t x = 0; x < 64; ++x) { h ^= px(&im, x, y); h *= 16777619u; }
    save_ppm(&im, "golden");
    printf("     golden scene hash %08x\n", h);
    CHECK("golden scene hash unchanged", h == 0xa893deebu);
}

int main(void) {
    test_interior();
    test_colour();
    test_shared_edges();
    test_outside();
    test_zero_area();
    test_winding();
    test_div64();
    test_golden();
    printf("gfx3d raster tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
