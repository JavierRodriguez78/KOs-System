// Ceniza: quads, colours and boxes (see mesh.h)
#include "mesh.h"
#include "render.h"

kos_g3d_vertex_t* cz_quad(cz_mesh* m) {
    if (m->quads >= m->cap) return 0;
    return &m->v[4 * m->quads++];
}

void cz_set(kos_g3d_vertex_t* v, float x, float y, float z, kos_fx u, kos_fx t, uint32_t c) {
    v->x = cz_fx(x);
    v->y = cz_fx(y);
    v->z = cz_fx(z);
    v->u = u;
    v->v = t;
    v->color = c;
}

uint32_t cz_mix(uint32_t a, uint32_t b, int k) {    // k/256 of b
    const int r = ((int)((a >> 16) & 255) * (256 - k) + (int)((b >> 16) & 255) * k) / 256;
    const int g = ((int)((a >> 8) & 255) * (256 - k) + (int)((b >> 8) & 255) * k) / 256;
    const int bl = ((int)(a & 255) * (256 - k) + (int)(b & 255) * k) / 256;
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)bl;
}

uint32_t cz_scale_color(uint32_t c, int k) {
    int r = (int)((c >> 16) & 255) * k / 256, g = (int)((c >> 8) & 255) * k / 256, b = (int)(c & 255) * k / 256;
    r = cz_clampi(r, 0, 255);
    g = cz_clampi(g, 0, 255);
    b = cz_clampi(b, 0, 255);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

// Corner i of a box: bit 0 +x, bit 1 +y, bit 2 +z. Each face lists its corners
// counter-clockwise as seen from outside (cz_test checks it)
const uint8_t k_faces[6][4] = {
    { 5, 1, 3, 7 },   // +x
    { 0, 4, 6, 2 },   // -x
    { 4, 5, 7, 6 },   // +z
    { 1, 0, 2, 3 },   // -z
    { 2, 6, 7, 3 },   // +y
    { 1, 5, 4, 0 },   // -y
};
static const int k_face_shade[6] = { 218, 180, 200, 160, 256, 115 };

static uint32_t cz_lit_color(uint32_t color, int shade, cz_rgb l) {
    const float k = (float)shade / 256.0f;
    const int r = cz_clampi(cz_round((float)((color >> 16) & 255) * k * l.r), 0, 255);
    const int g = cz_clampi(cz_round((float)((color >> 8) & 255) * k * l.g), 0, 255);
    const int b = cz_clampi(cz_round((float)(color & 255) * k * l.b), 0, 255);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

// A box of half sizes (hx, hy, hz) centred at (x, y, z), turned by yaw about
// the vertical axis (local +x becomes (cos yaw, sin yaw)), in a light
void cz_box(cz_mesh* m, float x, float y, float z, float hx, float hy, float hz, float yaw,
                   uint32_t color, cz_rgb light) {
    const float c = cz_cosf(yaw), s = cz_sinf(yaw);
    float px[8], py[8], pz[8];
    for (int i = 0; i < 8; ++i) {
        const float lx = (i & 1) ? hx : -hx, ly = (i & 2) ? hy : -hy, lz = (i & 4) ? hz : -hz;
        px[i] = x + lx * c - lz * s;
        py[i] = y + ly;
        pz[i] = z + lx * s + lz * c;
    }
    for (int f = 0; f < 6; ++f) {
        kos_g3d_vertex_t* q = cz_quad(m);
        if (!q) return;
        const uint32_t fc = light.r < 0.0f ? color : cz_lit_color(color, k_face_shade[f], light);
        for (int k = 0; k < 4; ++k) {
            const int i = k_faces[f][k];
            cz_set(&q[k], px[i], py[i], pz[i], 0, 0, fc);
        }
    }
}

int cz_render_box_debug(kos_g3d_vertex_t out[24], float x, float y, float z, float hx, float hy, float hz, float yaw) {
    cz_mesh m = { out, 0, 6 };
    cz_box(&m, x, y, z, hx, hy, hz, yaw, 0xFFFFFF, CZ_GLOW);
    return m.quads;
}
