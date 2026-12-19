// Ceniza: the world (see world.h)
//
// Done in integers: under QEMU the x87 is emulated, and every float turned
// into an integer reloads its control word. Points of the world are in half
// cells; distances to the camera in 1/256 of a cell.
#include "world.h"
#include "lighting.h"
#include "atlas.h"

#define CZ_SPLIT     11       // light off by more than this (of 255) inside a patch: split it
#define CZ_SPLIT_NEAR 2       // only patches in the nearest buckets (5 cells): far away they are small
#define CZ_BUCKETS 8

static kos_g3d_vertex_t g_world[CZ_MAX_QUADS * 4];
static kos_g3d_vertex_t g_sorted[CZ_MAX_QUADS * 4];
static uint8_t g_world_band[CZ_MAX_QUADS];      // distance bucket: nearest drawn first
uint8_t g_vis[CZ_MAP_MAX][CZ_MAP_MAX];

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
int cz_build_world(const cz_game* g, const cz_cam* c, float half_fov, cz_mesh* out, uint32_t* cells) {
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
