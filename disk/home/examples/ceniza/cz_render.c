// Ceniza: the frame (see cz_render.h)
#include "cz_render.h"
#include "cz_light.h"

#define CZ_MAX_QUADS      4096
#define CZ_WEAPON_QUADS   1024
#define CZ_FAR            40.0f
#define CZ_NEAR           0.08f
#define CZ_FOV_Y_DEG      62

static kos_g3d_vertex_t g_world[CZ_MAX_QUADS * 4];
static kos_g3d_vertex_t g_sorted[CZ_MAX_QUADS * 4];
static uint8_t g_world_band[CZ_MAX_QUADS];      // distance bucket: nearest drawn first
#define CZ_BUCKETS 8
static kos_g3d_vertex_t g_things[CZ_MAX_QUADS * 4];
static kos_g3d_vertex_t g_weapon[CZ_WEAPON_QUADS * 4];
static kos_g3d_vertex_t g_hud[CZ_MAX_QUADS * 4];
static uint16_t g_index[CZ_MAX_QUADS * 6];
static int g_index_ready;
static uint8_t g_vis[CZ_MAP_MAX][CZ_MAP_MAX];

typedef struct cz_mesh {
    kos_g3d_vertex_t* v;
    int quads, cap;
} cz_mesh;

static inline kos_fx cz_fx(float f) { return cz_round(f * 65536.0f); }

static kos_g3d_vertex_t* cz_quad(cz_mesh* m) {
    if (m->quads >= m->cap) return 0;
    return &m->v[4 * m->quads++];
}

static void cz_set(kos_g3d_vertex_t* v, float x, float y, float z, kos_fx u, kos_fx t, uint32_t c) {
    v->x = cz_fx(x);
    v->y = cz_fx(y);
    v->z = cz_fx(z);
    v->u = u;
    v->v = t;
    v->color = c;
}

// ---- Colours -------------------------------------------------------------------

static uint32_t cz_mix(uint32_t a, uint32_t b, int k) {    // k/256 of b
    const int r = ((int)((a >> 16) & 255) * (256 - k) + (int)((b >> 16) & 255) * k) / 256;
    const int g = ((int)((a >> 8) & 255) * (256 - k) + (int)((b >> 8) & 255) * k) / 256;
    const int bl = ((int)(a & 255) * (256 - k) + (int)(b & 255) * k) / 256;
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)bl;
}

static uint32_t cz_scale_color(uint32_t c, int k) {
    int r = (int)((c >> 16) & 255) * k / 256, g = (int)((c >> 8) & 255) * k / 256, b = (int)(c & 255) * k / 256;
    r = cz_clampi(r, 0, 255);
    g = cz_clampi(g, 0, 255);
    b = cz_clampi(b, 0, 255);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

// ---- Boxes -----------------------------------------------------------------------

// Corner i of a box: bit 0 +x, bit 1 +y, bit 2 +z. Each face lists its corners
// counter-clockwise as seen from outside (cz_test checks it)
static const uint8_t k_faces[6][4] = {
    { 5, 1, 3, 7 },   // +x
    { 0, 4, 6, 2 },   // -x
    { 4, 5, 7, 6 },   // +z
    { 1, 0, 2, 3 },   // -z
    { 2, 6, 7, 3 },   // +y
    { 1, 5, 4, 0 },   // -y
};
static const int k_face_shade[6] = { 218, 180, 200, 160, 256, 115 };

// The light a box is drawn in, with fog (1.0: its colour as given); a
// negative r: the box glows, its colour as it is
static const cz_rgb CZ_GLOW = { -1.0f, -1.0f, -1.0f };

static uint32_t cz_lit_color(uint32_t color, int shade, cz_rgb l) {
    const float k = (float)shade / 256.0f;
    const int r = cz_clampi(cz_round((float)((color >> 16) & 255) * k * l.r), 0, 255);
    const int g = cz_clampi(cz_round((float)((color >> 8) & 255) * k * l.g), 0, 255);
    const int b = cz_clampi(cz_round((float)(color & 255) * k * l.b), 0, 255);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

// A box of half sizes (hx, hy, hz) centred at (x, y, z), turned by yaw about
// the vertical axis (local +x becomes (cos yaw, sin yaw)), in a light
static void cz_box(cz_mesh* m, float x, float y, float z, float hx, float hy, float hz, float yaw,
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

// ---- The camera ----------------------------------------------------------------

typedef struct cz_cam {
    float x, y, z, yaw, pitch;
} cz_cam;

static cz_cam cz_camera(const cz_game* g, const cz_view* v) {
    cz_cam c;
    c.x = g->px;
    c.z = g->pz;
    c.yaw = g->yaw;
    c.pitch = 0.0f;
    c.y = CZ_EYE_HEIGHT + g->bob * 0.03f * cz_absf(cz_sinf(g->bob_phase));
    if (v->screen == CZ_SCREEN_TITLE) {
        c.x = g->lv->start_x;
        c.z = g->lv->start_z;
        c.yaw = g->lv->start_yaw + v->time * 0.18f;
        c.y = CZ_EYE_HEIGHT;
    } else if (v->screen == CZ_SCREEN_DEAD) {
        const float t = cz_minf(1.0f, g->state_t / 0.8f);
        c.y = CZ_EYE_HEIGHT - (CZ_EYE_HEIGHT - 0.12f) * t;
        c.pitch = 0.25f * t;
    }
    return c;
}

// ---- Light -----------------------------------------------------------------------

#define CZ_FOG_START 3.5f
#define CZ_FOG_END   23.0f
#define CZ_MAX_DYN   8
#define CZ_SPLIT     11       // light off by more than this (of 255) inside a patch: split it
#define CZ_SPLIT_NEAR 2       // only patches in the nearest buckets (5 cells): far away they are small

static cz_lightmap g_lm;
// The fog, by squared distance: index d^2 in quarters of a cell^2, 0..256
#define CZ_FOG_LUT 2304
static uint16_t g_fog_lut[CZ_FOG_LUT];
static int g_cam256[3];
static const cz_level* g_lm_level;

// The lights of this frame that move, and the camera the fog is measured from
static struct {
    float x, y, z;
    int n;
    cz_lamp dyn[CZ_MAX_DYN];
} g_fl;

void cz_render_prepare(const cz_level* lv) {
    cz_light_build(&g_lm, lv);
    g_lm_level = lv;
}

const cz_lightmap* cz_render_lightmap(void) { return &g_lm; }

static void cz_add_dyn(float x, float y, float z, float r, float g, float b, float radius) {
    if (g_fl.n >= CZ_MAX_DYN) return;
    cz_lamp* l = &g_fl.dyn[g_fl.n++];
    l->x = x;
    l->y = y;
    l->z = z;
    l->color.r = r;
    l->color.g = g;
    l->color.b = b;
    l->radius = radius;
}

static void cz_fog_init(void) {
    if (g_fog_lut[0]) return;
    for (int i = 0; i < CZ_FOG_LUT; ++i) {
        const float d = cz_sqrtf(((float)i + 0.5f) * 0.25f);
        float f = cz_clampf((CZ_FOG_END - d) / (CZ_FOG_END - CZ_FOG_START), 0.0f, 1.0f);
        g_fog_lut[i] = (uint16_t)(f * f * (3.0f - 2.0f * f) * 256.0f + 0.5f);
    }
}

// The muzzle flash and the fireballs
static void cz_frame_lights(const cz_game* g, const cz_cam* c) {
    g_fl.x = c->x;
    g_fl.y = c->y;
    g_fl.z = c->z;
    g_cam256[0] = (int)(c->x * 256.0f);
    g_cam256[1] = (int)(c->y * 256.0f);
    g_cam256[2] = (int)(c->z * 256.0f);
    cz_fog_init();
    g_fl.n = 0;
    if (g->flash_t > 0.0f) {
        const float k = cz_minf(1.0f, g->flash_t / 0.06f);
        cz_add_dyn(g->px + cz_cosf(g->yaw) * 0.6f, 0.5f, g->pz + cz_sinf(g->yaw) * 0.6f, 1.7f * k, 1.25f * k,
                   0.6f * k, 6.5f);
    }
    for (int i = 0; i < CZ_MAX_SHOTS; ++i)
        if (g->shots[i].alive) cz_add_dyn(g->shots[i].x, 0.45f, g->shots[i].z, 1.5f, 0.62f, 0.16f, 3.4f);
}

// 1 near the camera, to 0 in the fog
static float cz_fog(float x, float y, float z) {
    const float dx = x - g_fl.x, dy = y - g_fl.y, dz = z - g_fl.z;
    const float i = (dx * dx + dy * dy + dz * dz) * 4.0f;
    return i >= (float)CZ_FOG_LUT ? 0.0f : (float)g_fog_lut[(int)i] * (1.0f / 256.0f);
}

// Light from the lights that move, at a point facing n (n zero: from every side)
static cz_rgb cz_dyn_light(cz_rgb c, float x, float y, float z, float nx, float ny, float nz) {
    for (int i = 0; i < g_fl.n; ++i) {
        const cz_lamp* l = &g_fl.dyn[i];
        const float dx = l->x - x, dy = l->y - y, dz = l->z - z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= l->radius * l->radius) continue;
        float facing = 1.0f;
        if (nx != 0.0f || ny != 0.0f || nz != 0.0f) {
            const float d = cz_sqrtf(d2) + 1e-4f;
            facing = ((dx * nx + dy * ny + dz * nz) / d + 0.3f) / 1.3f;
            if (facing <= 0.0f) continue;
        }
        const float e = 1.0f - d2 / (l->radius * l->radius);
        const float k = facing * e * e;
        c.r += l->color.r * k;
        c.g += l->color.g * k;
        c.b += l->color.b * k;
    }
    return c;
}

// A vertex of the world: its light from the map, the lights that move, the fog
static uint32_t cz_vertex_color(cz_rgb l, float x, float y, float z, float nx, float ny, float nz) {
    l = cz_dyn_light(l, x, y, z, nx, ny, nz);
    const float f = cz_fog(x, y, z);
    l.r *= f;
    l.g *= f;
    l.b *= f;
    return cz_rgb_pack(l);
}

// The light a thing standing at (x, z) is drawn in: the floor's there, a
// little brighter (it is closer to the lamps), the lights that move, the fog
static cz_rgb cz_thing_light(float x, float y, float z) {
    cz_rgb l = cz_light_floor(&g_lm, x, z);
    l.r = l.r * 1.15f + 0.04f;
    l.g = l.g * 1.15f + 0.04f;
    l.b = l.b * 1.15f + 0.04f;
    l = cz_dyn_light(l, x, y, z, 0.0f, 0.0f, 0.0f);
    const float f = cz_fog(x, y, z);
    l.r *= f;
    l.g *= f;
    l.b *= f;
    return l;
}

// ---- The world --------------------------------------------------------------------
//
// Done in integers: under QEMU the x87 is emulated, and every float turned
// into an integer reloads its control word. Points of the world are in half
// cells; distances to the camera in 1/256 of a cell.



// Squared distance from the camera to a point in half cells, in 1/65536 cell^2
static int32_t cz_d2_half(int hx, int hy, int hz) {
    const int32_t dx = hx * 128 - g_cam256[0], dy = hy * 128 - g_cam256[1], dz = hz * 128 - g_cam256[2];
    return dx * dx + dy * dy + dz * dz;
}

static int cz_fog_d2(int32_t d2) {
    const int32_t i = d2 >> 14;
    return i >= CZ_FOG_LUT ? 0 : g_fog_lut[i];
}

static int cz_bucket_d2(int32_t d2) {
    // (2.5 k)^2 cells^2 in 1/65536: k^2 * 409600
    int k = 1;
    while (k < CZ_BUCKETS && d2 >= (int32_t)k * k * 409600) ++k;
    return k - 1;
}

static uint32_t cz_scale_packed(uint32_t c, int f) {
    return ((((c >> 16) & 255) * (uint32_t)f) >> 8) << 16 | ((((c >> 8) & 255) * (uint32_t)f) >> 8) << 8 |
           (((c & 255) * (uint32_t)f) >> 8);
}

// A surface as 3 x 3 points (s along its first edge, t along the second):
// positions in half cells, texture coordinates and light. Drawn as one quad,
// or four where the light inside it is not what its corners give: a
// shadow's edge
typedef struct cz_patch {
    int16_t h[3][3][3];
    kos_fx uv[3][3][2];
    uint32_t l[3][3];
    float n[3];
    int dyn;            // lit by a light that moves too
} cz_patch;

static int cz_chan(uint32_t c, int k) { return (int)((c >> (8 * k)) & 255); }

static int cz_patch_split(const cz_patch* q) {
    for (int s = 0; s < 3; ++s)
        for (int t = 0; t < 3; ++t) {
            if (s != 1 && t != 1) continue;       // the corners themselves
            // What the corners give there
            const int s0 = s == 1 ? 0 : s, s1 = s == 1 ? 2 : s, t0 = t == 1 ? 0 : t, t1 = t == 1 ? 2 : t;
            for (int k = 0; k < 3; ++k) {
                const int e = cz_chan(q->l[s0][t0], k) + cz_chan(q->l[s1][t0], k) + cz_chan(q->l[s0][t1], k) +
                              cz_chan(q->l[s1][t1], k);
                const int diff = 4 * cz_chan(q->l[s][t], k) - e;
                if (diff > 4 * CZ_SPLIT || diff < -4 * CZ_SPLIT) return 1;
            }
        }
    return 0;
}

// Whether a light that moves reaches the patch around half-cell point (hx, hz)
static int cz_patch_dyn(int hx, int hz) {
    for (int i = 0; i < g_fl.n; ++i) {
        const float dx = g_fl.dyn[i].x - (float)hx * 0.5f, dz = g_fl.dyn[i].z - (float)hz * 0.5f;
        const float r = g_fl.dyn[i].radius + 0.75f;
        if (dx * dx + dz * dz < r * r) return 1;
    }
    return 0;
}

static void cz_patch_quad(cz_mesh* m, const cz_patch* q, const int st[4][2], int bucket) {
    kos_g3d_vertex_t* v = cz_quad(m);
    if (!v) return;
    g_world_band[m->quads - 1] = (uint8_t)bucket;
    for (int k = 0; k < 4; ++k) {
        const int s = st[k][0], t = st[k][1];
        const int16_t* h = q->h[s][t];
        uint32_t c = q->l[s][t];
        if (q->dyn)
            c = cz_rgb_pack(cz_dyn_light(cz_rgb_unpack(c), (float)h[0] * 0.5f, (float)h[1] * 0.5f, (float)h[2] * 0.5f,
                                         q->n[0], q->n[1], q->n[2]));
        v[k].x = (kos_fx)h[0] * (KOS_FX_ONE / 2);
        v[k].y = (kos_fx)h[1] * (KOS_FX_ONE / 2);
        v[k].z = (kos_fx)h[2] * (KOS_FX_ONE / 2);
        v[k].u = q->uv[s][t][0];
        v[k].v = q->uv[s][t][1];
        v[k].color = cz_scale_packed(c, cz_fog_d2(cz_d2_half(h[0], h[1], h[2])));
    }
}

// Corners in the order (0,0), (2,0), (2,2), (0,2): counter-clockwise from the front
static void cz_patch_emit(cz_mesh* m, cz_patch* q, int bucket) {
    q->dyn = g_fl.n > 0 && cz_patch_dyn(q->h[1][1][0], q->h[1][1][2]);
    if (bucket >= CZ_SPLIT_NEAR || !cz_patch_split(q)) {
        static const int k_whole[4][2] = { { 0, 0 }, { 2, 0 }, { 2, 2 }, { 0, 2 } };
        cz_patch_quad(m, q, k_whole, bucket);
        return;
    }
    for (int s0 = 0; s0 < 2; ++s0)
        for (int t0 = 0; t0 < 2; ++t0) {
            const int st[4][2] = { { s0, t0 }, { s0 + 1, t0 }, { s0 + 1, t0 + 1 }, { s0, t0 + 1 } };
            cz_patch_quad(m, q, st, bucket);
        }
}

// Texture coordinates of an atlas tile over the patch: u along s, v back along t
static void cz_patch_tile(cz_patch* q, int kind) {
    kos_fx u0, v0, u1, v1;
    cz_atlas_uv(kind, &u0, &v0, &u1, &v1);
    for (int s = 0; s < 3; ++s)
        for (int t = 0; t < 3; ++t) {
            q->uv[s][t][0] = u0 + (u1 - u0) / 2 * s;
            q->uv[s][t][1] = v1 - (v1 - v0) / 2 * t;
        }
}

static void cz_floor_patch(cz_mesh* m, const cz_level* lv, int x, int z, int bucket) {
    cz_patch q;
    const int exit = lv->floor[z][x] == CZ_FLOOR_EXIT;
    int32_t fu, fv;
    cz_atlas_floor_uv(0.0f, 0.0f, &fu, &fv);
    for (int s = 0; s < 3; ++s)                   // s along z, t along x
        for (int t = 0; t < 3; ++t) {
            q.h[s][t][0] = (int16_t)(2 * x + t);
            q.h[s][t][1] = 0;
            q.h[s][t][2] = (int16_t)(2 * z + s);
            // A cell of floor is 8192 in the atlas's 16.16 coordinates
            q.uv[s][t][0] = fu + 4096 * t;
            q.uv[s][t][1] = fv + 4096 * s;
            // The exit glows: as bright as painted
            q.l[s][t] = exit ? 0xFFFFFFu : g_lm.floor[CZ_LSUB * z + s][CZ_LSUB * x + t];
        }
    if (exit) cz_patch_tile(&q, CZ_TEX_EXIT);
    q.n[0] = 0.0f; q.n[1] = 1.0f; q.n[2] = 0.0f;
    cz_patch_emit(m, &q, bucket);
}

static void cz_ceiling_patch(cz_mesh* m, int x, int z, int bucket) {
    cz_patch q;
    for (int s = 0; s < 3; ++s)                   // s along z, t from x + 1 back to x
        for (int t = 0; t < 3; ++t) {
            q.h[s][t][0] = (int16_t)(2 * x + 2 - t);
            q.h[s][t][1] = 2;
            q.h[s][t][2] = (int16_t)(2 * z + s);
            q.l[s][t] = g_lm.ceiling[CZ_LSUB * z + s][CZ_LSUB * x + CZ_LSUB - t];
        }
    cz_patch_tile(&q, CZ_TEX_CEILING);
    q.n[0] = 0.0f; q.n[1] = -1.0f; q.n[2] = 0.0f;
    cz_patch_emit(m, &q, bucket);
}

// The wall on side d of the empty cell (x, z), when the camera can see its face
static void cz_wall_patch(cz_mesh* m, int x, int z, int d, int kind) {
    const int fx = cz_side_dx[d], fz = cz_side_dz[d];
    const int wx = 2 * x + 1 + fx, wz = 2 * z + 1 + fz;               // in half cells
    // Seen from behind: the camera not on the cell's side of the face
    if ((g_cam256[0] - wx * 128) * -fx + (g_cam256[2] - wz * 128) * -fz <= 0) return;
    const int rx = -fz, rz = fx;                                       // half the face, to the right
    cz_patch q;
    for (int s = 0; s < 3; ++s)                   // s from left to right, t from the floor up
        for (int t = 0; t < 3; ++t) {
            q.h[s][t][0] = (int16_t)(wx + rx * (s - 1));
            q.h[s][t][1] = (int16_t)t;
            q.h[s][t][2] = (int16_t)(wz + rz * (s - 1));
            q.l[s][t] = g_lm.wall[z][x][d][s][t];
        }
    cz_patch_tile(&q, kind);
    q.n[0] = (float)-fx; q.n[1] = 0.0f; q.n[2] = (float)-fz;
    cz_patch_emit(m, &q, cz_bucket_d2(cz_d2_half(wx, 1, wz)));
}

static int cz_wall_kind(uint8_t cell) {
    return cell == CZ_CELL_METAL ? CZ_TEX_METAL : cell == CZ_CELL_MOSS ? CZ_TEX_MOSS : CZ_TEX_BRICK;
}

static uint8_t cz_cell_or_brick(const cz_level* lv, int x, int z) {
    if (x < 0 || z < 0 || x >= lv->w || z >= lv->h) return CZ_CELL_BRICK;
    return lv->cell[z][x];
}

// A soft shadow on the floor under a thing: the floor's own texture, darker
// in the middle (2 x 2 quads around a dark centre, the edge as bright as the
// floor)
static void cz_blob(cz_mesh* m, const cz_level* lv, float x, float z, float r, float strength) {
    const int cx = cz_floori(x), cz = cz_floori(z);
    if (cx < 0 || cz < 0 || cx >= lv->w || cz >= lv->h || lv->floor[cz][cx] == CZ_FLOOR_EXIT) return;
    if (!g_vis[cz][cx]) return;
    const int bucket = cz_bucket_d2(cz_d2_half(2 * cx + 1, 0, 2 * cz + 1));
    float px[3][3], pz[3][3];
    uint32_t col[3][3];
    kos_fx u[3][3], v[3][3];
    for (int j = 0; j < 3; ++j)
        for (int i = 0; i < 3; ++i) {
            px[j][i] = x + r * (float)(i - 1);
            pz[j][i] = z + r * (float)(j - 1);
            cz_rgb l = cz_light_floor(&g_lm, px[j][i], pz[j][i]);
            if (i == 1 && j == 1) {
                l.r *= 1.0f - strength;
                l.g *= 1.0f - strength;
                l.b *= 1.0f - strength;
            }
            col[j][i] = cz_vertex_color(l, px[j][i], 0.006f, pz[j][i], 0.0f, 1.0f, 0.0f);
            cz_atlas_floor_uv(px[j][i] - (float)cx, pz[j][i] - (float)cz, &u[j][i], &v[j][i]);
        }
    for (int j = 0; j < 2; ++j)
        for (int i = 0; i < 2; ++i) {
            kos_g3d_vertex_t* q = cz_quad(m);
            if (!q) return;
            g_world_band[m->quads - 1] = (uint8_t)bucket;
            // Counter-clockwise seen from above: (i, j), (i, j + 1), (i + 1, j + 1), (i + 1, j)
            static const int k_c[4][2] = { { 0, 0 }, { 0, 1 }, { 1, 1 }, { 1, 0 } };
            for (int k = 0; k < 4; ++k) {
                const int a = i + k_c[k][0], b = j + k_c[k][1];
                cz_set(&q[k], px[b][a], 0.006f, pz[b][a], u[b][a], v[b][a], col[b][a]);
            }
        }
}

// Quads nearest first, so the depth test throws away what is hidden behind
// them before it is shaded
static int cz_build_world(const cz_game* g, const cz_cam* c, float half_fov, cz_mesh* out, uint32_t* cells) {
    const cz_level* lv = g->lv;
    cz_mesh m = { g_world, 0, CZ_MAX_QUADS };
    *cells = (uint32_t)cz_level_visible(lv, c->x, c->z, c->yaw, half_fov, CZ_FAR * 0.6f, g_vis);
    for (int z = 0; z < lv->h; ++z)
        for (int x = 0; x < lv->w; ++x) {
            if (!g_vis[z][x]) continue;
            const int bucket = cz_bucket_d2(cz_d2_half(2 * x + 1, 1, 2 * z + 1));
            cz_floor_patch(&m, lv, x, z, bucket);
            cz_ceiling_patch(&m, x, z, bucket);
            for (int d = 0; d < 4; ++d) {
                const uint8_t n = cz_cell_or_brick(lv, x + cz_side_dx[d], z + cz_side_dz[d]);
                if (n != CZ_CELL_EMPTY) cz_wall_patch(&m, x, z, d, cz_wall_kind(n));
            }
        }
    // Shadows under the things
    for (int i = 0; i < g->nenemies; ++i) {
        const cz_enemy* e = &g->enemies[i];
        if (e->state == CZ_AI_DEAD) continue;
        cz_blob(&m, lv, e->x, e->z, e->kind == CZ_ENEMY_RONDADOR ? 0.46f : 0.40f,
                e->kind == CZ_ENEMY_RONDADOR ? 0.62f : 0.42f);
    }
    for (int i = 0; i < g->nitems; ++i) {
        const cz_item* it = &g->items[i];
        if (it->taken || it->kind == CZ_ITEM_LAMP) continue;
        cz_blob(&m, lv, it->x, it->z, 0.30f, 0.5f);
    }
    // Counting sort by distance
    int start[CZ_BUCKETS + 1] = { 0 };
    for (int i = 0; i < m.quads; ++i) ++start[g_world_band[i] + 1];
    for (int b = 0; b < CZ_BUCKETS; ++b) start[b + 1] += start[b];
    for (int i = 0; i < m.quads; ++i) {
        const int to = start[g_world_band[i]]++;
        for (int k = 0; k < 4; ++k) g_sorted[4 * to + k] = g_world[4 * i + k];
    }
    out->v = g_sorted;
    out->quads = m.quads;
    out->cap = CZ_MAX_QUADS;
    return m.quads;
}

// ---- Models -----------------------------------------------------------------------
//
// The monsters and the weapon are built from a few solid shapes (boxes that
// may taper and lean, bevelled boxes, tubes and cones) placed in frames that
// turn at the joints. Every face finds its own winding (outward from the
// centre of its shape), is left out when it faces away from the eye (gfx3d
// would drop it, after transforming it), and is shaded by its normal:
// lighter facing up and facing the eye, so rounded shapes look round.

#define CZ_GLOWS 0x01000000u        // a colour flag: drawn as it is, unlit
#define CZ_NEAR_MODELS 8.0f         // monsters farther away are drawn with a few boxes

typedef struct cz_xf {
    float o[3];
    float x[3], y[3], z[3];         // ahead, up, right
} cz_xf;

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
static void cz_model_begin(cz_mesh* m, float ex, float ey, float ez, float cx, float cy, float cz, cz_rgb light) {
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

static cz_xf cz_xf_at(float x, float y, float z, float yaw) {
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
static cz_xf cz_turn(const cz_xf* f, float px, float py, float pz, int axis, float a) {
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
static void cz_mbox(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, float tx, float tz,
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

static void cz_mcube(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, uint32_t color) {
    cz_mbox(f, cx, cy, cz, hx, hy, hz, 1.0f, 1.0f, 0.0f, color);
}

// A box with its edges and corners cut by e: 6 faces, 12 bevels, 8 corners
static void cz_mbevel(const cz_xf* f, float cx, float cy, float cz, float hx, float hy, float hz, float e, uint32_t color) {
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
static void cz_mtube(const cz_xf* f, float ax, float ay, float az, float bx, float by, float bz, float ra, float rb,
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

// ---- Things -----------------------------------------------------------------------

// A box placed at local (lx ahead, ly up, lz to the right) of a thing at
// (x, z) facing yaw
static void cz_part(cz_mesh* m, float x, float z, float yaw, float lx, float ly, float lz,
                    float hx, float hy, float hz, uint32_t color, cz_rgb light) {
    const float c = cz_cosf(yaw), s = cz_sinf(yaw);
    cz_box(m, x + lx * c - lz * s, ly, z + lx * s + lz * c, hx, hy, hz, yaw, color, light);
}

static void cz_rondador_far(cz_mesh* m, const cz_enemy* e, cz_rgb light) {
    const int dead = e->state == CZ_AI_DEAD;
    const float sq = dead ? cz_maxf(0.18f, 1.0f - e->dead_t * 2.5f) : 1.0f;
    uint32_t skin = 0x6B5A70, dark = 0x3A2E40;
    if (e->hurt_t > 0.0f) { skin = cz_mix(skin, 0xFFFFFF, 150); dark = cz_mix(dark, 0xFFFFFF, 150); }
    if (dead) { skin = cz_scale_color(skin, 170); dark = cz_scale_color(dark, 170); }
    const float step = dead ? 0.0f : cz_sinf(e->anim) * 0.08f;
    const float reach = (!dead && e->state == CZ_AI_ATTACK) ? 0.1f : 0.0f;
    const float hunch = dead ? 0.0f : 0.02f * cz_sinf(e->anim * 0.5f);
    const float arm = 0.12f + reach + (dead ? 0.0f : cz_sinf(e->anim + 1.5f) * 0.03f);
    const float x = e->x, z = e->z, yaw = e->yaw;
    cz_part(m, x, z, yaw, step, 0.14f * sq, -0.1f, 0.06f, 0.14f * sq, 0.05f, dark, light);        // legs
    cz_part(m, x, z, yaw, -step, 0.14f * sq, 0.1f, 0.06f, 0.14f * sq, 0.05f, dark, light);
    cz_part(m, x, z, yaw, -0.02f, (0.42f + hunch) * sq, 0.0f, 0.14f, 0.16f * sq, 0.16f, skin, light);   // body
    cz_part(m, x, z, yaw, 0.12f, (0.62f + hunch) * sq, 0.0f, 0.09f, 0.08f * sq, 0.09f, dark, light);    // head
    if (!dead) {                                                                                         // eyes
        cz_part(m, x, z, yaw, 0.215f, 0.64f + hunch, -0.04f, 0.012f, 0.015f, 0.02f, 0xFFE040, CZ_GLOW);
        cz_part(m, x, z, yaw, 0.215f, 0.64f + hunch, 0.04f, 0.012f, 0.015f, 0.02f, 0xFFE040, CZ_GLOW);
    }
    cz_part(m, x, z, yaw, arm, 0.40f * sq, -0.21f, 0.16f, 0.04f * sq, 0.04f, skin, light);            // arms
    cz_part(m, x, z, yaw, arm, 0.40f * sq, 0.21f, 0.16f, 0.04f * sq, 0.04f, skin, light);
}

static void cz_centinela_far(cz_mesh* m, const cz_enemy* e, cz_rgb light) {
    const int dead = e->state == CZ_AI_DEAD;
    const float sq = dead ? cz_maxf(0.2f, 1.0f - e->dead_t * 2.0f) : 1.0f;
    uint32_t metal = 0x7A7F88, dark = 0x3C4048;
    if (e->hurt_t > 0.0f) { metal = cz_mix(metal, 0xFFFFFF, 150); dark = cz_mix(dark, 0xFFFFFF, 150); }
    if (dead) { metal = cz_scale_color(metal, 150); dark = cz_scale_color(dark, 150); }
    const float bob = dead ? 0.0f : 0.03f * cz_sinf(e->anim * 1.3f);
    // The core glows brighter as the next shot comes
    const int charge = dead ? 0 : cz_clampi((int)((1.0f - e->attack_t) * 200.0f), 0, 200);
    const uint32_t core = dead ? 0x302010 : cz_mix(0xA04010, 0xFFD080, charge);
    const cz_rgb glow = dead ? light : CZ_GLOW;
    const float x = e->x, z = e->z, yaw = e->yaw;
    cz_part(m, x, z, yaw, 0.0f, 0.12f * sq + bob, 0.0f, 0.16f, 0.05f * sq, 0.16f, dark, light);          // hover base
    cz_part(m, x, z, yaw, 0.0f, (0.45f + bob) * sq, 0.0f, 0.18f, 0.24f * sq, 0.2f, metal, light);        // body
    cz_part(m, x, z, yaw, 0.03f, (0.78f + bob) * sq, 0.0f, 0.12f, 0.08f * sq, 0.12f, metal, light);      // head
    cz_part(m, x, z, yaw, 0.15f, (0.79f + bob) * sq, 0.0f, 0.01f, 0.025f * sq, 0.09f,
            dead ? 0x301010 : 0xFF3030, glow);                                                           // visor
    cz_part(m, x, z, yaw, 0.185f, (0.48f + bob) * sq, 0.0f, 0.01f, 0.07f * sq, 0.07f, core, glow);       // core
    cz_part(m, x, z, yaw, 0.15f, (0.5f + bob) * sq, -0.27f, 0.18f, 0.05f * sq, 0.05f, dark, light);      // cannons
    cz_part(m, x, z, yaw, 0.15f, (0.5f + bob) * sq, 0.27f, 0.18f, 0.05f * sq, 0.05f, dark, light);
}

// A rondador up close: a hunched ghoul. Legs swing at the hips and bend at
// the knees as it walks; its arms reach ahead and slash when it attacks,
// its jaw opens; dead, it falls on its back
static void cz_rondador(cz_mesh* m, const cz_enemy* e, cz_rgb light) {
    const int dead = e->state == CZ_AI_DEAD;
    uint32_t skin = 0x6E5C72, dark = 0x3A2E40, bone = 0xCFC2A6, gums = 0x4A1018;
    if (e->hurt_t > 0.0f) {
        skin = cz_mix(skin, 0xFFFFFF, 150);
        dark = cz_mix(dark, 0xFFFFFF, 150);
    }
    if (dead) {
        skin = cz_scale_color(skin, 170);
        dark = cz_scale_color(dark, 170);
    }
    const float fall = dead ? cz_minf(1.0f, e->dead_t * 3.0f) : 0.0f;
    const float walk = dead ? 0.0f : e->anim;
    const float swing = (!dead && e->state == CZ_AI_ATTACK) ? cz_clampf((1.1f - e->attack_t) / 0.3f, 0.0f, 1.0f) : 0.0f;
    const float slash = cz_sinf(swing * CZ_PI);
    const float hunch = dead ? 0.0f : 0.05f * cz_sinf(e->anim * 0.5f);
    cz_model_begin(m, g_fl.x, g_fl.y, g_fl.z, e->x, 0.4f, e->z, light);
    const cz_xf base = cz_xf_at(e->x, fall * 0.1f, e->z, e->yaw);
    const cz_xf root = cz_turn(&base, -fall * 0.2f, 0.0f, 0.0f, 2, fall * 1.4f);

    for (int side = -1; side <= 1; side += 2) {           // legs
        const float phase = walk + (side > 0 ? CZ_PI : 0.0f);
        const float hip_a = dead ? 0.25f + 0.1f * (float)side : cz_sinf(phase) * 0.45f;
        const float knee_a = dead ? -0.5f : -(0.25f + 0.55f * cz_maxf(0.0f, cz_cosf(phase)));
        const cz_xf hip = cz_turn(&root, 0.0f, 0.31f, 0.085f * (float)side, 2, hip_a);
        cz_mtube(&hip, 0.0f, 0.0f, 0.0f, 0.035f, -0.15f, 0.0f, 0.055f, 0.042f, 6, 0, dark);
        const cz_xf knee = cz_turn(&hip, 0.035f, -0.15f, 0.0f, 2, knee_a);
        cz_mtube(&knee, 0.0f, 0.0f, 0.0f, -0.02f, -0.14f, 0.0f, 0.042f, 0.03f, 6, 0, dark);
        const cz_xf ankle = cz_turn(&knee, -0.02f, -0.14f, 0.0f, 2, -knee_a - hip_a);
        cz_mbox(&ankle, 0.035f, -0.015f, 0.0f, 0.065f, 0.018f, 0.038f, 0.7f, 0.9f, 0.0f, dark);
    }
    cz_mbox(&root, -0.01f, 0.31f, 0.0f, 0.085f, 0.05f, 0.12f, 1.0f, 1.0f, 0.0f, dark);          // hips

    const cz_xf spine = cz_turn(&root, -0.02f, 0.32f, 0.0f, 2, -(0.38f + hunch + slash * 0.25f));
    cz_mbox(&spine, 0.0f, 0.14f, 0.0f, 0.1f, 0.14f, 0.13f, 1.15f, 1.3f, 0.02f, skin);          // chest
    for (int k = 0; k < 3; ++k) {
        cz_mcube(&spine, 0.105f + 0.007f * (float)k, 0.07f + 0.055f * (float)k, 0.0f, 0.008f, 0.009f,
                 0.12f + 0.02f * (float)k, dark);                                                 // ribs
        cz_mbox(&spine, -0.11f - 0.006f * (float)k, 0.06f + 0.07f * (float)k, 0.0f, 0.022f, 0.022f, 0.018f,
                1.0f, 1.0f, -0.03f, bone);                                                         // spine
    }

    const float jaw_open = dead ? 0.6f : 0.12f + 0.06f * cz_sinf(e->anim * 2.0f) + 0.55f * slash;
    const cz_xf head = cz_turn(&spine, 0.04f, 0.28f, 0.0f, 2, 0.45f + hunch);
    cz_mtube(&head, -0.02f, -0.03f, 0.0f, 0.01f, 0.06f, 0.0f, 0.05f, 0.04f, 6, 0, skin);        // neck
    cz_mbevel(&head, 0.05f, 0.1f, 0.0f, 0.085f, 0.068f, 0.078f, 0.026f, dark);                  // skull
    cz_mcube(&head, 0.12f, 0.135f, 0.0f, 0.02f, 0.013f, 0.072f, cz_scale_color(dark, 200));     // brow
    if (!dead)
        for (int side = -1; side <= 1; side += 2)
            cz_mcube(&head, 0.137f, 0.108f, 0.034f * (float)side, 0.01f, 0.012f, 0.017f, 0xFFE040u | CZ_GLOWS);
    cz_mcube(&head, 0.08f, 0.045f, 0.0f, 0.05f, 0.012f, 0.05f, gums);                            // mouth
    for (int side = -1; side <= 1; side += 2)                                                     // fangs
        cz_mbox(&head, 0.12f, 0.04f, 0.028f * (float)side, 0.008f, -0.018f, 0.007f, 0.2f, 0.2f, 0.0f, bone);
    const cz_xf jaw = cz_turn(&head, 0.0f, 0.05f, 0.0f, 2, -jaw_open);
    cz_mbox(&jaw, 0.075f, -0.02f, 0.0f, 0.065f, 0.017f, 0.058f, 1.0f, 1.0f, 0.0f, skin);

    for (int side = -1; side <= 1; side += 2) {           // arms
        const float sway = dead ? 0.0f : cz_sinf(walk + (side > 0 ? 0.0f : CZ_PI)) * 0.18f;
        const float lift = dead ? 0.35f + 0.25f * (float)side : 0.95f + sway + slash * 1.1f;
        const cz_xf sh = cz_turn(&spine, 0.0f, 0.25f, 0.165f * (float)side, 2, lift);
        const cz_xf arm = cz_turn(&sh, 0.0f, 0.0f, 0.0f, 0, -0.18f * (float)side);
        cz_mbevel(&arm, 0.0f, 0.0f, 0.0f, 0.045f, 0.045f, 0.045f, 0.015f, skin);              // shoulder
        cz_mtube(&arm, 0.0f, 0.0f, 0.0f, 0.0f, -0.16f, 0.0f, 0.038f, 0.03f, 6, 0, skin);
        const cz_xf elbow = cz_turn(&arm, 0.0f, -0.16f, 0.0f, 2, dead ? 0.2f : 0.55f - slash * 0.4f);
        cz_mtube(&elbow, 0.0f, 0.0f, 0.0f, 0.0f, -0.15f, 0.0f, 0.03f, 0.024f, 6, 0, skin);
        cz_mbox(&elbow, 0.0f, -0.17f, 0.0f, 0.02f, 0.025f, 0.035f, 1.0f, 1.0f, 0.0f, skin);     // hand
        for (int k = -1; k <= 1; ++k)                                                             // claws
            cz_mtube(&elbow, 0.004f, -0.19f, 0.022f * (float)k, 0.03f, -0.26f, 0.026f * (float)k, 0.009f, 0.0f, 4, 0,
                     bone);
    }
}

// A centinela up close: a hovering sentry with a glowing core that charges
// before each shot, a visor, an antenna and two cannons that kick back;
// dead, it drops and tips over
static void cz_centinela(cz_mesh* m, const cz_enemy* e, cz_rgb light, float t) {
    const int dead = e->state == CZ_AI_DEAD;
    uint32_t metal = 0x7A7F88, dark = 0x3C4048, brass = 0x8A6A3A;
    if (e->hurt_t > 0.0f) {
        metal = cz_mix(metal, 0xFFFFFF, 150);
        dark = cz_mix(dark, 0xFFFFFF, 150);
    }
    if (dead) {
        metal = cz_scale_color(metal, 150);
        dark = cz_scale_color(dark, 150);
    }
    const float fall = dead ? cz_minf(1.0f, e->dead_t * 2.5f) : 0.0f;
    const float bob = dead ? 0.0f : 0.03f * cz_sinf(e->anim * 1.3f);
    const int charge = dead ? 0 : cz_clampi((int)((1.0f - e->attack_t) * 200.0f), 0, 200);
    const uint32_t core = dead ? 0x302010u : cz_mix(0xA04010, 0xFFD080, charge) | CZ_GLOWS;
    const uint32_t red = dead ? 0x301010u : 0xFF3030u | CZ_GLOWS;
    const float kick = (!dead && e->state == CZ_AI_ATTACK) ? cz_clampf((e->attack_t - 1.2f) * 2.0f, 0.0f, 1.0f) : 0.0f;
    cz_model_begin(m, g_fl.x, g_fl.y, g_fl.z, e->x, 0.45f, e->z, light);
    const cz_xf base = cz_xf_at(e->x, bob - fall * 0.07f, e->z, e->yaw);
    const cz_xf root = cz_turn(&base, 0.0f, 0.0f, 0.0f, 0, fall * 0.55f);

    if (!dead) {                                          // the thruster's flame
        const uint32_t flame = cz_mix(0x3060FF, 0xA0D0FF, 128 + (int)(100.0f * cz_sinf(t * 23.0f))) | CZ_GLOWS;
        cz_mtube(&root, 0.0f, 0.08f, 0.0f, 0.0f, 0.0f, 0.0f, 0.08f, 0.0f, 6, 0, flame);
    }
    cz_mtube(&root, 0.0f, 0.07f, 0.0f, 0.0f, 0.17f, 0.0f, 0.13f, 0.17f, 8, 3, dark);           // hover base
    cz_mbevel(&root, 0.0f, 0.42f, 0.0f, 0.17f, 0.22f, 0.19f, 0.05f, metal);                     // body
    cz_mtube(&root, 0.0f, 0.27f, 0.0f, 0.0f, 0.31f, 0.0f, 0.2f, 0.2f, 8, 3, dark);              // belt
    for (int side = -1; side <= 1; side += 2)
        cz_mbox(&root, -0.01f, 0.45f, 0.195f * (float)side, 0.13f, 0.14f, 0.02f, 0.85f, 1.0f, 0.0f, dark);
    cz_mtube(&root, 0.16f, 0.45f, 0.0f, 0.205f, 0.45f, 0.0f, 0.085f, 0.085f, 8, 0, brass);     // core ring
    cz_mtube(&root, 0.15f, 0.45f, 0.0f, 0.19f, 0.45f, 0.0f, 0.065f, 0.06f, 8, 2, core);         // core
    cz_mtube(&root, 0.0f, 0.62f, 0.0f, 0.0f, 0.71f, 0.0f, 0.06f, 0.05f, 6, 0, dark);            // neck
    cz_mbevel(&root, 0.02f, 0.77f, 0.0f, 0.12f, 0.075f, 0.12f, 0.035f, metal);                  // head
    cz_mcube(&root, 0.13f, 0.78f, 0.0f, 0.012f, 0.022f, 0.088f, red);                           // visor
    cz_mtube(&root, -0.05f, 0.83f, 0.06f, -0.05f, 0.97f, 0.06f, 0.008f, 0.006f, 4, 0, dark);    // antenna
    cz_mcube(&root, -0.05f, 0.975f, 0.06f, 0.014f, 0.014f, 0.014f,
             (!dead && cz_sinf(t * 6.0f) > 0.0f) ? 0xFF4040u | CZ_GLOWS : 0x502020u);
    for (int side = -1; side <= 1; side += 2) {           // cannons
        cz_mbevel(&root, 0.0f, 0.55f, 0.25f * (float)side, 0.07f, 0.06f, 0.05f, 0.02f, dark);
        const cz_xf gun = cz_turn(&root, -kick * 0.05f, 0.52f, 0.27f * (float)side, 2, kick * 0.15f);
        cz_mtube(&gun, 0.02f, 0.0f, 0.0f, 0.27f, 0.0f, 0.0f, 0.042f, 0.038f, 8, 1, metal);
        cz_mtube(&gun, 0.24f, 0.0f, 0.0f, 0.3f, 0.0f, 0.0f, 0.052f, 0.052f, 8, 0, dark);       // muzzle
        cz_mtube(&gun, 0.24f, 0.0f, 0.0f, 0.285f, 0.0f, 0.0f, 0.034f, 0.034f, 6, 2, core);     // bore
    }
}

static void cz_item_model(cz_mesh* m, const cz_item* it, float t, cz_rgb light) {
    const float spin = t * 1.5f + it->x * 3.0f, y = 0.18f + 0.04f * cz_sinf(t * 3.0f + it->z);
    switch (it->kind) {
        case CZ_ITEM_HEALTH:
            cz_box(m, it->x, y, it->z, 0.12f, 0.08f, 0.12f, spin, 0xE8E8E8, light);
            cz_box(m, it->x, y + 0.085f, it->z, 0.09f, 0.01f, 0.03f, spin, 0xD02020, light);
            cz_box(m, it->x, y + 0.085f, it->z, 0.03f, 0.01f, 0.09f, spin, 0xD02020, light);
            break;
        case CZ_ITEM_BULLETS:
            cz_box(m, it->x, y, it->z, 0.1f, 0.06f, 0.07f, spin, 0xB08A3A, light);
            cz_box(m, it->x, y + 0.065f, it->z, 0.1f, 0.008f, 0.07f, spin, 0x6A5020, light);
            break;
        case CZ_ITEM_SHELLS:
            cz_box(m, it->x, y, it->z, 0.1f, 0.07f, 0.08f, spin, 0xA03020, light);
            cz_box(m, it->x, y, it->z, 0.102f, 0.02f, 0.082f, spin, 0xC8A040, light);
            break;
        case CZ_ITEM_SHOTGUN: {
            const float c = cz_cosf(spin), s = cz_sinf(spin);
            cz_box(m, it->x + 0.06f * c, y, it->z + 0.06f * s, 0.2f, 0.03f, 0.04f, spin, 0x303034, light);
            cz_box(m, it->x - 0.2f * c, y - 0.02f, it->z - 0.2f * s, 0.1f, 0.04f, 0.035f, spin, 0x6A4428, light);
            break;
        }
        case CZ_ITEM_LAMP:
            cz_box(m, it->x, 0.93f, it->z, 0.01f, 0.07f, 0.01f, 0.0f, 0x202020, light);
            cz_box(m, it->x, 0.82f, it->z, 0.07f, 0.05f, 0.07f, 0.0f, 0xFFE6A0, CZ_GLOW);
            break;
        default: break;
    }
}

static void cz_build_things(const cz_game* g, const cz_view* v, cz_mesh* m) {
    const cz_level* lv = g->lv;
    for (int i = 0; i < g->nitems; ++i) {
        const cz_item* it = &g->items[i];
        if (it->taken || !g_vis[cz_floori(it->z)][cz_floori(it->x)]) continue;
        cz_item_model(m, it, v->time, cz_thing_light(it->x, 0.3f, it->z));
    }
    for (int i = 0; i < g->nenemies; ++i) {
        const cz_enemy* e = &g->enemies[i];
        const int ex = cz_clampi(cz_floori(e->x), 0, CZ_MAP_MAX - 1), ez = cz_clampi(cz_floori(e->z), 0, CZ_MAP_MAX - 1);
        if (!g_vis[ez][ex]) continue;
        const cz_rgb light = cz_thing_light(e->x, 0.45f, e->z);
        const float dx = e->x - g_fl.x, dz = e->z - g_fl.z;
        const int near = dx * dx + dz * dz < CZ_NEAR_MODELS * CZ_NEAR_MODELS;
        if (e->kind == CZ_ENEMY_RONDADOR) {
            if (near) cz_rondador(m, e, light);
            else cz_rondador_far(m, e, light);
        } else {
            if (near) cz_centinela(m, e, light, v->time);
            else cz_centinela_far(m, e, light);
        }
    }
    for (int i = 0; i < CZ_MAX_SHOTS; ++i) {
        const cz_shot* s = &g->shots[i];
        if (!s->alive) continue;
        cz_box(m, s->x, 0.45f, s->z, 0.075f, 0.075f, 0.075f, v->time * 8.0f, 0xFF6A10, CZ_GLOW);
        cz_box(m, s->x, 0.45f, s->z, 0.06f, 0.09f, 0.06f, -v->time * 8.0f, 0xFFE070, CZ_GLOW);
    }
    for (int i = 0; i < CZ_MAX_PARTICLES; ++i) {
        const cz_particle* p = &g->particles[i];
        if (p->life <= 0.0f) continue;
        const float k = p->life / p->max_life, h = p->size * (0.4f + 0.6f * k);
        cz_box(m, p->x, p->y, p->z, h, h, h, p->x * 7.0f, p->color, CZ_GLOW);
    }
    // The exit: glowing cubes floating over it
    for (int z = 0; z < lv->h; ++z)
        for (int x = 0; x < lv->w; ++x) {
            if (lv->floor[z][x] != CZ_FLOOR_EXIT || !g_vis[z][x]) continue;
            for (int k = 0; k < 3; ++k) {
                const float a = v->time * 1.2f + (float)k * 2.1f;
                cz_box(m, x + 0.5f + 0.22f * cz_cosf(a), 0.3f + 0.2f * (float)k + 0.05f * cz_sinf(v->time * 2.0f + (float)k),
                       z + 0.5f + 0.22f * cz_sinf(a), 0.04f, 0.04f, 0.04f, a, 0x60FFD0, CZ_GLOW);
            }
        }
}

// ---- The weapon --------------------------------------------------------------------

// A right hand: a palm (in frame h, around the origin, fingers ahead along
// x, its back facing +z) with four fingers curled round a grip and a thumb
static void cz_hand(const cz_xf* h, uint32_t skin, uint32_t sleeve) {
    const uint32_t knuckle = cz_scale_color(skin, 225);
    cz_mbevel(h, 0.0f, 0.0f, 0.0f, 0.04f, 0.045f, 0.018f, 0.012f, skin);                         // palm
    for (int k = 0; k < 4; ++k) {                                                                 // fingers
        const float y = 0.03f - 0.022f * (float)k;
        cz_mcube(h, 0.045f, y, 0.0f, 0.014f, 0.0095f, 0.017f, knuckle);
        cz_mcube(h, 0.058f, y, -0.026f, 0.011f, 0.009f, 0.016f, skin);
    }
    cz_mtube(h, 0.0f, 0.04f, -0.01f, 0.05f, 0.055f, -0.03f, 0.013f, 0.011f, 6, 2, skin);       // thumb
    cz_mtube(h, -0.02f, -0.03f, 0.0f, -0.14f, -0.13f, 0.03f, 0.032f, 0.036f, 6, 0, skin);      // wrist
    cz_mtube(h, -0.1f, -0.1f, 0.022f, -0.45f, -0.38f, 0.1f, 0.05f, 0.06f, 8, 1, sleeve);        // sleeve
}

// The muzzle flash: a hot core and spikes, turned a little every shot
static void cz_flash(const cz_xf* f, float x, float size, float spin) {
    const cz_xf c = cz_turn(f, x, 0.0f, 0.0f, 0, spin);
    cz_mbevel(&c, 0.0f, 0.0f, 0.0f, size * 0.8f, size * 0.8f, size * 0.8f, size * 0.25f, 0xFFF4C0u | CZ_GLOWS);
    cz_mtube(&c, 0.0f, 0.0f, 0.0f, size * 3.2f, 0.0f, 0.0f, size * 0.7f, 0.0f, 5, 0, 0xFFD060u | CZ_GLOWS);
    for (int k = 0; k < 5; ++k) {
        const float a = CZ_TWO_PI * (float)k / 5.0f;
        cz_mtube(&c, 0.0f, 0.0f, 0.0f, size * 0.8f, cz_sinf(a) * size * 2.2f, cz_cosf(a) * size * 2.2f, size * 0.45f,
                 0.0f, 4, 0, 0xFF9020u | CZ_GLOWS);
    }
}

// In view space: x right, y up, -z ahead; the eye at the origin. Local +x of
// the weapon's frame is the barrel
static void cz_build_weapon(const cz_game* g, cz_mesh* m) {
    // Turned a little towards the crosshair
    const float turn = -CZ_HALF_PI - 0.08f;
    const float bx = g->bob * 0.010f * cz_sinf(g->bob_phase), by = g->bob * 0.008f * cz_absf(cz_cosf(g->bob_phase));
    const float lower = g->switch_t > 0.15f ? (0.3f - g->switch_t) : g->switch_t;   // down, then up
    const float ox = 0.11f + bx, oy = -0.12f + by - lower * 0.5f + g->recoil * 0.015f;
    const float oz = -0.40f + g->recoil * 0.04f;
    // The floor's light where the player stands, never quite dark, and the flash
    cz_rgb light = cz_light_floor(&g_lm, g->px, g->pz);
    light.r = cz_maxf(light.r * 1.1f, 0.40f);
    light.g = cz_maxf(light.g * 1.1f, 0.38f);
    light.b = cz_maxf(light.b * 1.1f, 0.42f);
    light = cz_dyn_light(light, g->px, 0.5f, g->pz, 0.0f, 0.0f, 0.0f);
    cz_model_begin(m, 0.0f, 0.0f, 0.0f, ox, oy, oz, light);
    const cz_xf at = cz_xf_at(ox, oy, oz, turn);
    const cz_xf f = cz_turn(&at, 0.0f, 0.0f, 0.0f, 2, g->recoil * 0.12f);     // the muzzle kicks up
    const uint32_t skin = 0xB08068, sleeve = 0x3C4230;
    const float spin = g->fire_t * 40.0f;
    if (g->weapon == CZ_WEAPON_PISTOL) {
        const uint32_t steel = 0x2C2E33, black = 0x1A1B1E;
        const float slide_back = g->recoil * 0.025f;
        cz_mbevel(&f, 0.04f - slide_back, 0.0f, 0.0f, 0.09f, 0.021f, 0.018f, 0.006f, steel);     // slide
        for (int k = 0; k < 4; ++k)                                                               // grip lines
            cz_mcube(&f, -0.025f - 0.01f * (float)k - slide_back, 0.002f, 0.0f, 0.0025f, 0.015f, 0.0188f, black);
        cz_mcube(&f, 0.06f - slide_back, 0.017f, 0.009f, 0.022f, 0.006f, 0.0095f, black);       // ejection port
        cz_mtube(&f, 0.1f, 0.0f, 0.0f, 0.135f, 0.0f, 0.0f, 0.009f, 0.009f, 8, 2, 0x45474D);      // barrel
        cz_mtube(&f, 0.13f, 0.0f, 0.0f, 0.1352f, 0.0f, 0.0f, 0.0055f, 0.0055f, 6, 2, 0x050505u | CZ_GLOWS);
        cz_mcube(&f, 0.115f - slide_back, 0.026f, 0.0f, 0.005f, 0.006f, 0.003f, 0x9A9CA2);       // sights
        for (int side = -1; side <= 1; side += 2)
            cz_mcube(&f, -0.035f - slide_back, 0.026f, 0.008f * (float)side, 0.005f, 0.006f, 0.004f, steel);
        cz_mcube(&f, -0.06f, 0.016f, 0.0f, 0.008f, 0.012f, 0.006f, steel);                     // hammer
        cz_mbox(&f, 0.02f, -0.032f, 0.0f, 0.065f, 0.012f, 0.016f, 1.0f, 1.0f, 0.0f, 0x3A3C42);   // frame
        cz_mcube(&f, 0.012f, -0.071f, 0.0f, 0.032f, 0.004f, 0.007f, 0x3A3C42);                  // guard
        cz_mcube(&f, 0.041f, -0.057f, 0.0f, 0.004f, 0.014f, 0.007f, 0x3A3C42);
        cz_mbox(&f, 0.012f, -0.054f, 0.0f, 0.004f, 0.011f, 0.004f, 1.0f, 1.0f, 0.006f, black);   // trigger
        const cz_xf grip = cz_turn(&f, -0.035f, -0.045f, 0.0f, 2, 0.22f);
        cz_mbevel(&grip, 0.0f, -0.04f, 0.0f, 0.026f, 0.05f, 0.0175f, 0.007f, 0x4A3020);
        const cz_xf hand = cz_turn(&grip, -0.012f, -0.05f, 0.026f, 1, 0.0f);
        cz_hand(&hand, skin, sleeve);
        if (g->flash_t > 0.0f) cz_flash(&f, 0.16f, 0.02f, spin);
    } else {
        const uint32_t blued = 0x3C3F46, wood = 0x7A5030, black = 0x0A0A0A;
        // The pump goes back and forth after each shot
        const float k = g->fire_t > 0.0f ? cz_clampf(1.0f - g->fire_t / 0.85f, 0.0f, 1.0f) : 0.0f;
        const float pump = (k > 0.25f && k < 0.85f) ? cz_sinf((k - 0.25f) / 0.6f * CZ_PI) * 0.07f : 0.0f;
        for (int side = -1; side <= 1; side += 2) {
            cz_mtube(&f, -0.03f, 0.0f, 0.017f * (float)side, 0.28f, 0.0f, 0.017f * (float)side, 0.016f, 0.016f, 8, 0,
                     blued);                                                                      // barrels
            cz_mtube(&f, 0.27f, 0.0f, 0.017f * (float)side, 0.2805f, 0.0f, 0.017f * (float)side, 0.0105f, 0.0105f, 6,
                     2, black | CZ_GLOWS);
        }
        cz_mcube(&f, 0.12f, 0.017f, 0.0f, 0.15f, 0.004f, 0.005f, blued);                         // rib
        cz_mcube(&f, 0.265f, 0.024f, 0.0f, 0.004f, 0.004f, 0.004f, 0xC8A040);                    // bead
        cz_mtube(&f, 0.0f, -0.032f, 0.0f, 0.24f, -0.032f, 0.0f, 0.016f, 0.016f, 8, 2, blued);   // magazine
        cz_mtube(&f, 0.03f - pump, -0.034f, 0.0f, 0.15f - pump, -0.034f, 0.0f, 0.029f, 0.029f, 8, 3, wood);
        for (int r = 0; r < 3; ++r)                                                               // grooves
            cz_mtube(&f, 0.055f + 0.03f * (float)r - pump, -0.034f, 0.0f, 0.062f + 0.03f * (float)r - pump, -0.034f,
                     0.0f, 0.0305f, 0.0305f, 8, 0, cz_scale_color(wood, 150));
        cz_mbevel(&f, -0.1f, -0.012f, 0.0f, 0.07f, 0.036f, 0.033f, 0.01f, 0x4A4D55);             // receiver
        cz_mcube(&f, -0.09f, 0.005f, 0.026f, 0.025f, 0.01f, 0.009f, black);                      // port
        cz_mcube(&f, -0.12f, -0.058f, 0.0f, 0.028f, 0.004f, 0.007f, 0x34363C);                   // guard
        cz_mbox(&f, -0.125f, -0.054f, 0.0f, 0.004f, 0.01f, 0.004f, 1.0f, 1.0f, 0.005f, black);
        const cz_xf stock = cz_turn(&f, -0.17f, -0.02f, 0.0f, 2, 0.14f);
        cz_mbox(&stock, -0.1f, -0.02f, 0.0f, 0.11f, -0.036f, 0.026f, 1.0f, 0.8f, 0.0f, wood);
        const cz_xf right = cz_turn(&stock, -0.02f, -0.06f, 0.03f, 2, 0.35f);
        cz_hand(&right, skin, sleeve);
        // The other hand holds the pump from below: fingers round its left
        // side, the thumb on its right, the arm down to the left
        const float hx = 0.09f - pump;
        cz_mbevel(&f, hx, -0.07f, -0.004f, 0.045f, 0.016f, 0.03f, 0.01f, skin);
        for (int j = 0; j < 4; ++j)
            cz_mcube(&f, hx - 0.03f + 0.02f * (float)j, -0.042f, -0.031f, 0.0085f, 0.02f, 0.01f, skin);
        cz_mtube(&f, hx - 0.02f, -0.055f, 0.022f, hx + 0.035f, -0.04f, 0.03f, 0.01f, 0.009f, 6, 2, skin);
        cz_mtube(&f, hx - 0.02f, -0.075f, -0.01f, hx - 0.17f, -0.2f, -0.1f, 0.03f, 0.036f, 6, 0, skin);
        cz_mtube(&f, hx - 0.13f, -0.17f, -0.08f, hx - 0.42f, -0.4f, -0.24f, 0.05f, 0.06f, 8, 1, sleeve);
        if (g->flash_t > 0.0f) cz_flash(&f, 0.3f, 0.03f, spin);
    }
}

// ---- Text and the HUD ----------------------------------------------------------------

// 5x7 glyphs, bit 4 is the left column, for ' ' (32) to 'Z' (90)
static const uint8_t k_font[59][7] = {
    { 0, 0, 0, 0, 0, 0, 0 },                                  // ' '
    { 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04 },             // !
    { 0x0A, 0x0A, 0, 0, 0, 0, 0 },                            // "
    { 0x0A, 0x1F, 0x0A, 0x0A, 0x1F, 0x0A, 0 },                // #
    { 0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04 },             // $
    { 0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03 },             // %
    { 0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D },             // &
    { 0x04, 0x04, 0, 0, 0, 0, 0 },                            // '
    { 0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02 },             // (
    { 0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08 },             // )
    { 0, 0x0A, 0x04, 0x1F, 0x04, 0x0A, 0 },                   // *
    { 0, 0x04, 0x04, 0x1F, 0x04, 0x04, 0 },                   // +
    { 0, 0, 0, 0, 0x0C, 0x04, 0x08 },                         // ,
    { 0, 0, 0, 0x1F, 0, 0, 0 },                               // -
    { 0, 0, 0, 0, 0, 0x0C, 0x0C },                            // .
    { 0x01, 0x01, 0x02, 0x04, 0x08, 0x10, 0x10 },             // /
    { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E },             // 0
    { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E },             // 1
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F },             // 2
    { 0x1F, 0x02, 0x04, 0x02, 0x01, 0x11, 0x0E },             // 3
    { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 },             // 4
    { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E },             // 5
    { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E },             // 6
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 },             // 7
    { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E },             // 8
    { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C },             // 9
    { 0, 0x0C, 0x0C, 0, 0x0C, 0x0C, 0 },                      // :
    { 0, 0x0C, 0x0C, 0, 0x0C, 0x04, 0x08 },                   // ;
    { 0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02 },             // <
    { 0, 0, 0x1F, 0, 0x1F, 0, 0 },                            // =
    { 0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08 },             // >
    { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04 },             // ?
    { 0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E },             // @
    { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },             // A
    { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E },             // B
    { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E },             // C
    { 0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C },             // D
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F },             // E
    { 0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10 },             // F
    { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F },             // G
    { 0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 },             // H
    { 0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E },             // I
    { 0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C },             // J
    { 0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11 },             // K
    { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F },             // L
    { 0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11 },             // M
    { 0x11, 0x11, 0x19, 0x15, 0x13, 0x11, 0x11 },             // N
    { 0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },             // O
    { 0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10 },             // P
    { 0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D },             // Q
    { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 },             // R
    { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E },             // S
    { 0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04 },             // T
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E },             // U
    { 0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04 },             // V
    { 0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A },             // W
    { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 },             // X
    { 0x11, 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04 },             // Y
    { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F },             // Z
};

typedef struct cz_hud {
    cz_mesh m;
    float sx, sy;           // NDC per pixel
} cz_hud;

#define CZ_Z_TEXT   0.10f
#define CZ_Z_SHADOW 0.20f
#define CZ_Z_PANEL  0.30f

static void cz_rect(cz_hud* h, float x, float y, float w, float ht, uint32_t color, float z) {
    kos_g3d_vertex_t* q = cz_quad(&h->m);
    if (!q) return;
    const float x0 = x * h->sx - 1.0f, x1 = (x + w) * h->sx - 1.0f;
    const float y0 = 1.0f - (y + ht) * h->sy, y1 = 1.0f - y * h->sy;
    cz_set(&q[0], x0, y0, z, 0, 0, color);
    cz_set(&q[1], x1, y0, z, 0, 0, color);
    cz_set(&q[2], x1, y1, z, 0, 0, color);
    cz_set(&q[3], x0, y1, z, 0, 0, color);
}

int cz_text_width(const char* s, int scale) {
    int n = 0;
    while (s[n]) ++n;
    return n ? (n * 6 - 1) * scale : 0;
}

// Each glyph as a few rectangles (x, y, w, h in font pixels), made once:
// rows of pixels merged sideways, then downwards while the rows below are
// the same. A letter is 3 to 8 rectangles instead of a quad per pixel run
#define CZ_GLYPH_RECTS 14
static uint8_t g_glyph_rects[59][CZ_GLYPH_RECTS][4];
static uint8_t g_glyph_count[59];
static int g_glyphs_ready;

static void cz_glyphs_init(void) {
    for (int ch = 0; ch < 59; ++ch) {
        uint8_t used[7] = { 0 };
        int n = 0;
        for (int r = 0; r < 7; ++r)
            for (int c = 0; c < 5; ++c) {
                const uint8_t bit = (uint8_t)(0x10 >> c);
                if (!(k_font[ch][r] & bit) || (used[r] & bit)) continue;
                int c1 = c;
                uint8_t mask = 0;
                while (c1 < 5 && (k_font[ch][r] & (0x10 >> c1)) && !(used[r] & (0x10 >> c1))) mask |= (uint8_t)(0x10 >> c1++);
                int r1 = r + 1;
                while (r1 < 7 && (k_font[ch][r1] & mask) == mask && !(used[r1] & mask)) ++r1;
                for (int k = r; k < r1; ++k) used[k] |= mask;
                if (n < CZ_GLYPH_RECTS) {
                    g_glyph_rects[ch][n][0] = (uint8_t)c;
                    g_glyph_rects[ch][n][1] = (uint8_t)r;
                    g_glyph_rects[ch][n][2] = (uint8_t)(c1 - c);
                    g_glyph_rects[ch][n][3] = (uint8_t)(r1 - r);
                    ++n;
                }
            }
        g_glyph_count[ch] = (uint8_t)n;
    }
    g_glyphs_ready = 1;
}

static void cz_glyphs(cz_hud* h, float x, float y, int scale, uint32_t color, const char* s, float z) {
    if (!g_glyphs_ready) cz_glyphs_init();
    const float k = (float)scale;
    for (; *s; ++s, x += 6.0f * k) {
        int ch = (unsigned char)*s;
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        if (ch < 32 || ch > 'Z') ch = '?';
        ch -= 32;
        for (int i = 0; i < g_glyph_count[ch]; ++i) {
            const uint8_t* r = g_glyph_rects[ch][i];
            cz_rect(h, x + r[0] * k, y + r[1] * k, r[2] * k, r[3] * k, color, z);
        }
    }
}

// align: 0 left, 1 centre, 2 right of x
static void cz_text(cz_hud* h, float x, float y, int scale, uint32_t color, const char* s, int align) {
    const int w = cz_text_width(s, scale);
    if (align == 1) x -= (float)(w / 2);
    else if (align == 2) x -= (float)w;
    cz_glyphs(h, x, y, scale, color, s, CZ_Z_TEXT);
    cz_glyphs(h, x + (float)scale, y + (float)scale, scale, 0x000000, s, CZ_Z_SHADOW);
}

static char* cz_utoa(char* out, uint32_t v) {
    char tmp[12];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *out++ = tmp[--n];
    *out = 0;
    return out;
}

static char* cz_cat(char* out, const char* s) {
    while (*s) *out++ = *s++;
    *out = 0;
    return out;
}

static char* cz_time(char* out, float seconds) {
    const uint32_t t = (uint32_t)seconds;
    out = cz_utoa(out, t / 60);
    *out++ = ':';
    if (t % 60 < 10) *out++ = '0';
    return cz_utoa(out, t % 60);
}

static void cz_frame_border(cz_hud* h, float w, float ht, float left, float right, float top, uint32_t color) {
    cz_rect(h, 0, 0, w, top, color, CZ_Z_PANEL);
    cz_rect(h, 0, ht - top, w, top, color, CZ_Z_PANEL);
    cz_rect(h, 0, top, left, ht - 2 * top, color, CZ_Z_PANEL);
    cz_rect(h, w - right, top, right, ht - 2 * top, color, CZ_Z_PANEL);
}

static void cz_build_hud(const cz_game* g, const cz_view* v, cz_hud* h) {
    const float w = (float)v->width, ht = (float)v->height;
    const int s = v->height >= 480 ? 2 : 1;
    char buf[64];
    char* p;

    if (v->screen == CZ_SCREEN_TITLE) {
        cz_text(h, w / 2, ht * 0.12f, 6 * s, 0xE07020, "CENIZA", 1);
        cz_text(h, w / 2, ht * 0.12f + 48.0f * (float)s, s, 0xC0B0A0, "UN DESCENSO A LA FUNDICION", 1);
        if (((int)(v->time * 2.0f)) & 1) cz_text(h, w / 2, ht * 0.45f, 2 * s, 0xFFE070, "ENTER: JUGAR", 1);
        cz_text(h, w / 2, ht * 0.45f + 20.0f * (float)s, 2 * s, 0xD0C8C0, "ESC: SALIR", 1);
        const float y = ht * 0.68f;
        cz_text(h, w / 2, y, s, 0xB0A8A0, "WASD O FLECHAS: MOVER   MAYUS: CORRER", 1);
        cz_text(h, w / 2, y + 10.0f * (float)s, s, 0xB0A8A0, "CTRL, ESPACIO O CLIC: DISPARAR", 1);
        cz_text(h, w / 2, y + 20.0f * (float)s, s, 0xB0A8A0, "CLIC DERECHO Y ARRASTRAR: MIRAR", 1);
        cz_text(h, w / 2, y + 30.0f * (float)s, s, 0xB0A8A0, "1, 2, Q: ARMA   M: MUSICA", 1);
        p = cz_cat(buf, "3D: ");
        p = cz_cat(p, v->renderer ? v->renderer : "?");
        p = cz_cat(p, v->music ? "   MUSICA: SI" : "   MUSICA: NO");
        cz_text(h, w / 2, ht - 12.0f * (float)s, s, 0x807870, buf, 1);
        return;
    }

    // Flashes around the edges: red when hurt (thicker on the side it came
    // from), yellow when something was picked up
    if (g->damage_t > 0.0f) {
        const float t = g->damage_t * ht * 0.06f;
        cz_frame_border(h, w, ht, t * (1.0f + cz_maxf(0.0f, -g->hurt_dir) * 1.5f),
                        t * (1.0f + cz_maxf(0.0f, g->hurt_dir) * 1.5f), t, 0xA00000);
    } else if (g->pickup_t > 0.0f) {
        const float t = g->pickup_t * ht * 0.02f;
        cz_frame_border(h, w, ht, t, t, t, 0xD0C040);
    }

    if (v->screen == CZ_SCREEN_DEAD) {
        cz_frame_border(h, w, ht, w * 0.04f, w * 0.04f, ht * 0.04f, 0x600000);
        cz_text(h, w / 2, ht * 0.3f, 4 * s, 0xE02020, "HAS CAIDO", 1);
        if (g->state_t > 1.0f) cz_text(h, w / 2, ht * 0.3f + 40.0f * (float)s, s, 0xE0D0D0, "ENTER: REINTENTAR    ESC: MENU", 1);
    } else if (v->screen == CZ_SCREEN_WON) {
        cz_text(h, w / 2, ht * 0.2f, 3 * s, 0x60FFD0, "NIVEL SUPERADO", 1);
        float y = ht * 0.2f + 36.0f * (float)s;
        p = cz_cat(buf, "TIEMPO  ");
        cz_time(p, g->time);
        cz_text(h, w / 2, y, 2 * s, 0xF0E8E0, buf, 1);
        p = cz_cat(buf, "ENEMIGOS  ");
        p = cz_utoa(p, (uint32_t)g->kills);
        p = cz_cat(p, "/");
        cz_utoa(p, (uint32_t)g->total_enemies);
        cz_text(h, w / 2, y + 18.0f * (float)s, 2 * s, 0xF0E8E0, buf, 1);
        p = cz_cat(buf, "OBJETOS  ");
        p = cz_utoa(p, (uint32_t)g->items_taken);
        p = cz_cat(p, "/");
        cz_utoa(p, (uint32_t)g->total_items);
        cz_text(h, w / 2, y + 36.0f * (float)s, 2 * s, 0xF0E8E0, buf, 1);
        if (g->state_t > 1.0f) cz_text(h, w / 2, y + 62.0f * (float)s, s, 0xE0D0D0, "ENTER: JUGAR DE NUEVO    ESC: MENU", 1);
    } else {
        // Crosshair
        const float cx = w / 2, cy = ht / 2, a = (float)(2 * s), l = (float)(3 * s), t = (float)s;
        cz_rect(h, cx - a - l, cy, l, t, 0xE0E0D0, CZ_Z_TEXT);
        cz_rect(h, cx + a + t, cy, l, t, 0xE0E0D0, CZ_Z_TEXT);
        cz_rect(h, cx, cy - a - l, t, l, 0xE0E0D0, CZ_Z_TEXT);
        cz_rect(h, cx, cy + a + t, t, l, 0xE0E0D0, CZ_Z_TEXT);
    }

    // Health, ammunition, monsters left, time
    const float bottom = ht - 25.0f * (float)s;
    cz_text(h, 6.0f * (float)s, bottom - 10.0f * (float)s, s, 0xC0B8B0, "SALUD", 0);
    cz_utoa(buf, (uint32_t)g->health);
    const uint32_t hc = g->health > 60 ? 0x70E070 : g->health > 30 ? 0xF0D040 : 0xF04030;
    cz_text(h, 6.0f * (float)s, bottom, 3 * s, hc, buf, 0);

    const int ammo = g->weapon == CZ_WEAPON_PISTOL ? g->bullets : g->shells;
    cz_text(h, w - 6.0f * (float)s, bottom - 10.0f * (float)s, s, 0xC0B8B0,
            g->weapon == CZ_WEAPON_PISTOL ? "PISTOLA - BALAS" : "ESCOPETA - CARTUCHOS", 2);
    cz_utoa(buf, (uint32_t)ammo);
    cz_text(h, w - 6.0f * (float)s, bottom, 3 * s, ammo > 0 ? 0xF0D890 : 0xF04030, buf, 2);

    p = cz_cat(buf, "ENEMIGOS ");
    p = cz_utoa(p, (uint32_t)g->kills);
    p = cz_cat(p, "/");
    cz_utoa(p, (uint32_t)g->total_enemies);
    cz_text(h, 6.0f * (float)s, 6.0f * (float)s, s, 0xD0C8C0, buf, 0);
    cz_time(buf, g->time);
    cz_text(h, w - 6.0f * (float)s, 6.0f * (float)s, s, 0xD0C8C0, buf, 2);
    if (v->fps > 0) {
        p = cz_utoa(buf, (uint32_t)v->fps);
        cz_cat(p, " FPS");
        cz_text(h, w - 6.0f * (float)s, 16.0f * (float)s, s, 0x908880, buf, 2);
    }
    if (g->msg_t > 0.0f && g->state == CZ_STATE_PLAYING)
        cz_text(h, w / 2, ht * 0.26f, 2 * s, 0xFFE070, g->msg, 1);
}

// ---- The frame --------------------------------------------------------------------

static uint32_t (*g_clock)(void);
static uint32_t g_draw_us;

static int32_t cz_draw(kos_g3d_context_t* ctx, const cz_mesh* m) {
    if (m->quads == 0) return KOS_GFX_OK;
    const uint32_t t0 = g_clock ? g_clock() : 0;
    const int32_t r = kos_g3d_draw_indexed(ctx, m->v, (uint32_t)m->quads * 4u, g_index, (uint32_t)m->quads * 6u);
    if (g_clock) g_draw_us += g_clock() - t0;
    return r;
}

int32_t cz_render_frame(kos_g3d_context_t* ctx, const cz_game* g, const kos_g3d_texture_t* atlas,
                        const cz_view* v, cz_render_stats* stats) {
    if (!g_index_ready) {
        for (int q = 0; q < CZ_MAX_QUADS; ++q) {
            const uint16_t b = (uint16_t)(4 * q);
            g_index[6 * q + 0] = b;
            g_index[6 * q + 1] = (uint16_t)(b + 1);
            g_index[6 * q + 2] = (uint16_t)(b + 2);
            g_index[6 * q + 3] = b;
            g_index[6 * q + 4] = (uint16_t)(b + 2);
            g_index[6 * q + 5] = (uint16_t)(b + 3);
        }
        g_index_ready = 1;
    }
    if (g->lv != g_lm_level) cz_render_prepare(g->lv);
    g_clock = v->clock_us;
    g_draw_us = 0;
    const uint32_t start_us = g_clock ? g_clock() : 0;
    const cz_cam cam = cz_camera(g, v);
    const float aspect = (float)v->width / (float)v->height;
    // Half the horizontal field of view, from the vertical one (62 degrees:
    // tan(31) = 0.6009), plus a margin for the cells at the edges
    const float half_fov = cz_atan2f(0.6009f * aspect, 1.0f) + 0.12f;

    kos_g3d_mat4_t proj, view, id;
    kos_g3d_mat4_perspective(&proj, KOS_G3D_DEG(CZ_FOV_Y_DEG), cz_fx(aspect), cz_fx(CZ_NEAR), cz_fx(CZ_FAR));
    const float cp = cz_cosf(cam.pitch);
    const kos_g3d_vec3_t eye = { cz_fx(cam.x), cz_fx(cam.y), cz_fx(cam.z) };
    const kos_g3d_vec3_t at = { cz_fx(cam.x + cz_cosf(cam.yaw) * cp), cz_fx(cam.y + cz_sinf(cam.pitch)),
                                cz_fx(cam.z + cz_sinf(cam.yaw) * cp) };
    const kos_g3d_vec3_t up = { 0, KOS_FX_ONE, 0 };
    kos_g3d_mat4_look_at(&view, &eye, &at, &up);
    kos_g3d_mat4_identity(&id);

    int32_t r = kos_g3d_clear(ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, CZ_FOG_COLOR);
    if (r != KOS_GFX_OK) return r;
    kos_g3d_set_projection(ctx, &proj);
    kos_g3d_set_view(ctx, &view);
    kos_g3d_set_model(ctx, &id);
    kos_g3d_set_cull(ctx, KOS_G3D_CULL_BACK);

    cz_frame_lights(g, &cam);
    cz_mesh world;
    uint32_t cells = 0;
    cz_build_world(g, &cam, half_fov, &world, &cells);
    if ((r = kos_g3d_set_texture(ctx, atlas)) != KOS_GFX_OK) return r;
    // The light tints the textures. A 3D device that cannot do it draws them
    // as painted (none such in KOs: gfx3d.md#textures)
    kos_g3d_set_texture_mode(ctx, KOS_G3D_TEXTURE_MODULATE);
    if ((r = cz_draw(ctx, &world)) != KOS_GFX_OK) return r;

    cz_mesh things = { g_things, 0, CZ_MAX_QUADS };
    cz_build_things(g, v, &things);
    kos_g3d_set_texture(ctx, (const kos_g3d_texture_t*)0);
    if ((r = cz_draw(ctx, &things)) != KOS_GFX_OK) return r;

    if (v->screen == CZ_SCREEN_PLAY || v->screen == CZ_SCREEN_WON) {
        cz_mesh weapon = { g_weapon, 0, CZ_WEAPON_QUADS };
        cz_build_weapon(g, &weapon);
        if ((r = kos_g3d_clear(ctx, KOS_G3D_CLEAR_DEPTH, 0)) != KOS_GFX_OK) return r;
        kos_g3d_set_view(ctx, &id);
        if ((r = cz_draw(ctx, &weapon)) != KOS_GFX_OK) return r;
    }

    cz_hud hud = { { g_hud, 0, CZ_MAX_QUADS }, 2.0f / (float)v->width, 2.0f / (float)v->height };
    cz_build_hud(g, v, &hud);
    if ((r = kos_g3d_clear(ctx, KOS_G3D_CLEAR_DEPTH, 0)) != KOS_GFX_OK) return r;
    kos_g3d_set_projection(ctx, &id);
    kos_g3d_set_view(ctx, &id);
    kos_g3d_set_cull(ctx, KOS_G3D_CULL_NONE);
    if ((r = cz_draw(ctx, &hud.m)) != KOS_GFX_OK) return r;

    if (stats) {
        stats->cells = cells;
        stats->world_quads = (uint32_t)world.quads;
        stats->thing_quads = (uint32_t)things.quads;
        stats->hud_quads = (uint32_t)hud.m.quads;
        stats->total_us = g_clock ? g_clock() - start_us : 0;
        stats->draw_us = g_draw_us;
    }
    return KOS_GFX_OK;
}
