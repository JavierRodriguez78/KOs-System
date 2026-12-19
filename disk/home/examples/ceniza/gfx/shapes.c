// Ceniza: the solid shapes models are built from (see shapes.h)
#include "shapes.h"
#include "render.h"

static struct {
    cz_mesh* m;
    float eye[3];
    float view[3];                  // unit, from the model towards the eye
    int lr, lg, lb;                 // its light, 256 = 1.0
    int keep_back;                  // tests: keep the faces turned away
} g_md;

void cz_render_debug_keep_back(int on) { g_md.keep_back = on; }

static int cz_light256(float v) { return cz_clampi(cz_round(v * 256.0f), 0, 1023); }

// Starts a model: where the eye is, its centre, the light it stands in
void cz_model_begin(cz_mesh* m, float ex, float ey, float ez, float cx, float cy, float cz, cz_rgb light) {
    g_md.m = m;
    g_md.eye[0] = ex;
    g_md.eye[1] = ey;
    g_md.eye[2] = ez;
    float v[3] = { ex - cx, ey - cy, ez - cz };
    const float l = cz_sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    for (int i = 0; i < 3; ++i) g_md.view[i] = l > 1e-6f ? v[i] / l : 0.0f;
    g_md.lr = cz_light256(light.r);
    g_md.lg = cz_light256(light.g);
    g_md.lb = cz_light256(light.b);
}

cz_xf cz_xf_at(float x, float y, float z, float yaw) {
    const float c = cz_cosf(yaw), s = cz_sinf(yaw);
    const cz_xf f = { { x, y, z }, { c, 0.0f, s }, { 0.0f, 1.0f, 0.0f }, { -s, 0.0f, c } };
    return f;
}

static void cz_xpt(const cz_xf* f, float lx, float ly, float lz, float out[3]) {
    for (int i = 0; i < 3; ++i) out[i] = f->o[i] + f->x[i] * lx + f->y[i] * ly + f->z[i] * lz;
}

// A frame at local point (px, py, pz) of f, turned by a about one of f's
// axes: 0 its x (roll: y towards z), 1 its y (yaw: x towards z), 2 its z
// (pitch: x towards y, so a positive a lifts what is ahead)
cz_xf cz_turn(const cz_xf* f, float px, float py, float pz, int axis, float a) {
    cz_xf r = *f;
    cz_xpt(f, px, py, pz, r.o);
    if (a == 0.0f) return r;
    const float c = cz_cosf(a), s = cz_sinf(a);
    const float *fu = axis == 0 ? f->y : f->x, *fv = axis == 2 ? f->y : f->z;
    float *u = axis == 0 ? r.y : r.x, *v = axis == 2 ? r.y : r.z;
    for (int i = 0; i < 3; ++i) {
        u[i] = fu[i] * c + fv[i] * s;
        v[i] = fv[i] * c - fu[i] * s;
    }
    return r;
}

static uint32_t cz_face_color(uint32_t color, int shade) {
    const uint32_t k[3] = { (uint32_t)g_md.lr, (uint32_t)g_md.lg, (uint32_t)g_md.lb };
    uint32_t out = 0;
    for (int i = 0; i < 3; ++i) {
        const uint32_t c = (color >> (16 - 8 * i)) & 255u;
        const uint32_t v = (((c * (uint32_t)shade) >> 8) * k[i]) >> 8;
        out |= (v > 255u ? 255u : v) << (16 - 8 * i);
    }
    return out;
}

// One face of a convex shape whose centre is ctr: a quad, or a triangle
// when two corners are the same point
static void cz_face(const float* a, const float* b, const float* c, const float* d, const float* ctr, uint32_t color) {
    const float e1[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] }, e2[3] = { d[0] - b[0], d[1] - b[1], d[2] - b[2] };
    float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
    float out = 0.0f;
    for (int i = 0; i < 3; ++i) out += n[i] * ((a[i] + b[i] + c[i] + d[i]) * 0.25f - ctr[i]);
    if (out < 0.0f) {               // listed clockwise from outside: the other way round
        const float* t = b;
        b = d;
        d = t;
        n[0] = -n[0];
        n[1] = -n[1];
        n[2] = -n[2];
    }
    const float facing = n[0] * (g_md.eye[0] - a[0]) + n[1] * (g_md.eye[1] - a[1]) + n[2] * (g_md.eye[2] - a[2]);
    if (facing <= 0.0f && !g_md.keep_back) return;
    const float len2 = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    if (len2 < 1e-16f) return;
    kos_g3d_vertex_t* q = cz_quad(g_md.m);
    if (!q) return;
    uint32_t col;
    if (color & CZ_GLOWS) {
        col = color & 0xFFFFFFu;
    } else {
        const float inv = 1.0f / cz_sqrtf(len2);
        const float ny = n[1] * inv, ne = (n[0] * g_md.view[0] + n[1] * g_md.view[1] + n[2] * g_md.view[2]) * inv;
        col = cz_face_color(color, cz_clampi(cz_round(108.0f + 56.0f * ny + 100.0f * cz_maxf(ne, 0.0f)), 40, 256));
    }
    cz_set(&q[0], a[0], a[1], a[2], 0, 0, col);
    cz_set(&q[1], b[0], b[1], b[2], 0, 0, col);
    cz_set(&q[2], c[0], c[1], c[2], 0, 0, col);
    cz_set(&q[3], d[0], d[1], d[2], 0, 0, col);
}

// A box centred at (cx, cy, cz) of frame f, half sizes (hx, hy, hz). Its
// top (+y) face is scaled by (tx, tz) and moved ahead by sx: a tapered,
// leaning box; a negative hy turns it upside down (tapered at the bottom)
void cz_mbox(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, float tx, float tz,
                    float sx, uint32_t color) {
    float p[8][3], ctr[3];
    for (int i = 0; i < 8; ++i) {
        const int top = i & 2;
        cz_xpt(f, cx + ((i & 1) ? hx : -hx) * (top ? tx : 1.0f) + (top ? sx : 0.0f), cy + (top ? hy : -hy),
               cz + ((i & 4) ? hz : -hz) * (top ? tz : 1.0f), p[i]);
    }
    cz_xpt(f, cx + sx * 0.5f, cy, cz, ctr);
    for (int k = 0; k < 6; ++k) cz_face(p[k_faces[k][0]], p[k_faces[k][1]], p[k_faces[k][2]], p[k_faces[k][3]], ctr, color);
}

void cz_mcube(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, uint32_t color) {
    cz_mbox(f, cx, cy, cz, hx, hy, hz, 1.0f, 1.0f, 0.0f, color);
}

// A box with its edges and corners cut by e: 6 faces, 12 bevels, 8 corners
void cz_mbevel(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, float e, uint32_t color) {
    // p[a][i]: corner i (bit 0 +x, 1 +y, 2 +z) with axis a at full size, the others cut
    float p[3][8][3], ctr[3];
    for (int a = 0; a < 3; ++a)
        for (int i = 0; i < 8; ++i) {
            float h[3] = { hx - e, hy - e, hz - e };
            h[a] += e;
            cz_xpt(f, cx + ((i & 1) ? h[0] : -h[0]), cy + ((i & 2) ? h[1] : -h[1]), cz + ((i & 4) ? h[2] : -h[2]),
                   p[a][i]);
        }
    cz_xpt(f, cx, cy, cz, ctr);
    for (int a = 0; a < 3; ++a) {
        const int b = (a + 1) % 3, c = (a + 2) % 3;
        for (int sa = 0; sa < 2; ++sa) {
            const int base = sa << a;
            // The face across axis a
            cz_face(p[a][base], p[a][base | 1 << b], p[a][base | 1 << b | 1 << c], p[a][base | 1 << c], ctr, color);
            // The bevels between it and axis b's faces
            for (int sb = 0; sb < 2; ++sb) {
                const int i = base | sb << b;
                cz_face(p[a][i], p[a][i | 1 << c], p[b][i | 1 << c], p[b][i], ctr, color);
            }
        }
    }
    for (int i = 0; i < 8; ++i) cz_face(p[0][i], p[1][i], p[2][i], p[2][i], ctr, color);
}

// A tube from local point (ax, ay, az) to (bx, by, bz) of frame f, radius
// ra at the first end and rb at the second (0: a cone), n sides (3..8);
// caps: 1 closes the first end, 2 the second
void cz_mtube(const cz_xf* f, float ax, float ay, float az, float bx, float by, float bz, float ra, float rb,
                     int n, int caps, uint32_t color) {
    static float ring[9][8][2];
    if (ring[3][0][0] == 0.0f)
        for (int k = 3; k <= 8; ++k)
            for (int i = 0; i < k; ++i) {
                const float t = CZ_PI * (2.0f * (float)i + 1.0f) / (float)k;
                ring[k][i][0] = cz_cosf(t);
                ring[k][i][1] = cz_sinf(t);
            }
    n = cz_clampi(n, 3, 8);
    float A[3], B[3], d[3];
    cz_xpt(f, ax, ay, az, A);
    cz_xpt(f, bx, by, bz, B);
    for (int i = 0; i < 3; ++i) d[i] = B[i] - A[i];
    // Two directions across the tube: u from the tube and f's y or x axis
    const float* ref = cz_absf(d[0] * f->y[0] + d[1] * f->y[1] + d[2] * f->y[2]) <
                               0.8f * cz_sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]) ? f->y : f->x;
    float u[3] = { d[1] * ref[2] - d[2] * ref[1], d[2] * ref[0] - d[0] * ref[2], d[0] * ref[1] - d[1] * ref[0] };
    float w[3] = { d[1] * u[2] - d[2] * u[1], d[2] * u[0] - d[0] * u[2], d[0] * u[1] - d[1] * u[0] };
    const float lu = cz_sqrtf(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]), lw = cz_sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
    if (lu < 1e-9f || lw < 1e-9f) return;
    float pa[8][3], pb[8][3], ctr[3];
    for (int k = 0; k < n; ++k)
        for (int i = 0; i < 3; ++i) {
            const float r = ring[n][k][0] * u[i] / lu + ring[n][k][1] * w[i] / lw;
            pa[k][i] = A[i] + r * ra;
            pb[k][i] = B[i] + r * rb;
        }
    for (int i = 0; i < 3; ++i) ctr[i] = (A[i] + B[i]) * 0.5f;
    for (int k = 0; k < n; ++k) {
        const int k1 = (k + 1) % n;
        cz_face(pa[k], pa[k1], pb[k1], pb[k], ctr, color);
    }
    for (int end = 0; end < 2; ++end) {
        if (!(caps & (1 << end))) continue;
        float (*p)[3] = end ? pb : pa;
        for (int i = 1; i + 1 < n; i += 2) cz_face(p[0], p[i], p[i + 1], p[i + 2 < n ? i + 2 : i + 1], ctr, color);
    }
}
