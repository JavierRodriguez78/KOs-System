// Ceniza: the light of a level (see cz_light.h)
#include "cz_light.h"

const int cz_side_dx[4] = { 1, -1, 0, 0 }, cz_side_dz[4] = { 0, 0, 1, -1 };

#define CZ_LAMP_Y       0.80f
#define CZ_LAMP_RADIUS  11.0f
#define CZ_LAMP_NEAR    3.2f       // distance at which a lamp has half its strength
#define CZ_EXIT_RADIUS  3.5f
#define CZ_SOFT         0.22f      // how far the lamp's ray targets are spread: soft shadows

static const cz_rgb k_ambient = { 0.25f, 0.24f, 0.30f };
static const cz_rgb k_lamp = { 1.45f, 1.0f, 0.62f };
static const cz_rgb k_exit = { 0.20f, 0.85f, 0.62f };

uint32_t cz_rgb_pack(cz_rgb c) {
    const int r = cz_clampi(cz_round(c.r * 255.0f), 0, 255);
    const int g = cz_clampi(cz_round(c.g * 255.0f), 0, 255);
    const int b = cz_clampi(cz_round(c.b * 255.0f), 0, 255);
    return (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

cz_rgb cz_rgb_unpack(uint32_t c) {
    const cz_rgb out = { (float)((c >> 16) & 255) / 255.0f, (float)((c >> 8) & 255) / 255.0f, (float)(c & 255) / 255.0f };
    return out;
}

static void cz_add_lamp(cz_lightmap* lm, float x, float y, float z, cz_rgb color, float radius) {
    if (lm->nlamps >= CZ_MAX_LIGHTS) return;
    cz_lamp* l = &lm->lamps[lm->nlamps++];
    l->x = x;
    l->y = y;
    l->z = z;
    l->color = color;
    l->radius = radius;
}

// How much of a lamp a point sees past the walls: 0..1, from rays to five
// points around it (counted in lm->rays)
static float cz_reach(cz_lightmap* lm, const cz_level* lv, const cz_lamp* l, float x, float z, int soft) {
    static const float k_off[5][2] = { { 0, 0 }, { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    const int n = soft ? 5 : 1;
    int seen = 0;
    for (int i = 0; i < n; ++i) {
        ++lm->rays;
        seen += cz_level_los(lv, l->x + k_off[i][0] * CZ_SOFT, l->z + k_off[i][1] * CZ_SOFT, x, z);
    }
    return (float)seen / (float)n;
}

// The light at a point facing (nx, ny, nz); lm may be const when rays is not
// counted: the build passes its own
static cz_rgb cz_light_point(cz_lightmap* lm, const cz_level* lv, float x, float y, float z, float nx, float ny,
                             float nz, float occlusion) {
    cz_rgb c = k_ambient;
    for (int i = 0; i < lm->nlamps; ++i) {
        const cz_lamp* l = &lm->lamps[i];
        const float dx = l->x - x, dy = l->y - y, dz = l->z - z;
        const float d2 = dx * dx + dy * dy + dz * dz;
        if (d2 >= l->radius * l->radius) continue;
        const float d = cz_sqrtf(d2) + 1e-4f;
        // Facing: a little light reaches surfaces turned away (wrap), as
        // light bounces in a room
        float facing = ((dx * nx + dy * ny + dz * nz) / d + 0.6f) / 1.6f;
        if (facing <= 0.0f) continue;
        const float near = l->radius == CZ_LAMP_RADIUS ? CZ_LAMP_NEAR : 1.0f;
        const float edge = 1.0f - d2 / (l->radius * l->radius);     // to zero at the radius
        const float k = facing * edge * edge / (1.0f + d2 / (near * near));
        if (k < 0.004f) continue;
        // Past the walls: from a point a little in front of the surface
        const float reach = cz_reach(lm, lv, l, x + nx * 0.04f, z + nz * 0.04f, l->radius == CZ_LAMP_RADIUS);
        c.r += l->color.r * k * reach;
        c.g += l->color.g * k * reach;
        c.b += l->color.b * k * reach;
    }
    c.r *= occlusion;
    c.g *= occlusion;
    c.b *= occlusion;
    return c;
}

cz_rgb cz_light_at_point(const cz_lightmap* lm, const cz_level* lv, float x, float y, float z, float nx, float ny,
                         float nz) {
    cz_lightmap* m = (cz_lightmap*)lm;      // only its ray counter changes
    const uint32_t rays = m->rays;
    const cz_rgb c = cz_light_point(m, lv, x, y, z, nx, ny, nz, 1.0f);
    m->rays = rays;
    return c;
}

static int cz_empty(const cz_level* lv, int x, int z) {
    return x >= 0 && z >= 0 && x < lv->w && z < lv->h && lv->cell[z][x] == CZ_CELL_EMPTY;
}

// A floor or ceiling sample at (i, j) / CZ_LSUB: it lies on the corners and
// edges of up to four cells. Moved a little into the empty ones (so its rays
// do not start on a wall's edge), and darker the more of them are walls
static void cz_grid_sample(cz_lightmap* lm, const cz_level* lv, int i, int j) {
    const float x = (float)i / CZ_LSUB, z = (float)j / CZ_LSUB;
    int cells = 0, walls = 0;
    float sx = 0.0f, sz = 0.0f;
    // Corners of cells: the four cells around; edge midpoints: two; centres: one
    const int on_x = (i % CZ_LSUB) == 0, on_z = (j % CZ_LSUB) == 0;
    const int x0 = on_x ? i / CZ_LSUB - 1 : i / CZ_LSUB, x1 = i / CZ_LSUB;
    const int z0 = on_z ? j / CZ_LSUB - 1 : j / CZ_LSUB, z1 = j / CZ_LSUB;
    for (int cz = z0; cz <= z1; ++cz)
        for (int cx = x0; cx <= x1; ++cx) {
            ++cells;
            if (!cz_empty(lv, cx, cz)) { ++walls; continue; }
            sx += (float)cx + 0.5f;
            sz += (float)cz + 0.5f;
        }
    if (walls == cells) {                       // inside the walls: never seen
        lm->floor[j][i] = lm->ceiling[j][i] = 0;
        return;
    }
    const int open = cells - walls;
    sx = x + (sx / (float)open - x) * 0.08f;
    sz = z + (sz / (float)open - z) * 0.08f;
    const float occlusion = 1.0f - 0.32f * (float)walls / (float)cells;
    lm->floor[j][i] = cz_rgb_pack(cz_light_point(lm, lv, sx, 0.0f, sz, 0.0f, 1.0f, 0.0f, occlusion));
    lm->ceiling[j][i] = cz_rgb_pack(cz_light_point(lm, lv, sx, 1.0f, sz, 0.0f, -1.0f, 0.0f, occlusion * 0.9f));
}

void cz_light_build(cz_lightmap* lm, const cz_level* lv) {
    uint8_t* p = (uint8_t*)lm;
    for (uint32_t i = 0; i < sizeof *lm; ++i) p[i] = 0;
    for (int i = 0; i < lv->nspawns; ++i)
        if (lv->spawns[i].type == CZ_SPAWN_LAMP)
            cz_add_lamp(lm, lv->spawns[i].x + 0.5f, CZ_LAMP_Y, lv->spawns[i].z + 0.5f, k_lamp, CZ_LAMP_RADIUS);
    for (int z = 0; z < lv->h; ++z)
        for (int x = 0; x < lv->w; ++x)
            if (lv->floor[z][x] == CZ_FLOOR_EXIT) cz_add_lamp(lm, x + 0.5f, 0.25f, z + 0.5f, k_exit, CZ_EXIT_RADIUS);

    for (int j = 0; j <= lv->h * CZ_LSUB; ++j)
        for (int i = 0; i <= lv->w * CZ_LSUB; ++i) cz_grid_sample(lm, lv, i, j);

    for (int z = 0; z < lv->h; ++z)
        for (int x = 0; x < lv->w; ++x) {
            if (!cz_empty(lv, x, z)) continue;
            for (int d = 0; d < 4; ++d) {
                const int fx = cz_side_dx[d], fz = cz_side_dz[d];
                if (cz_empty(lv, x + fx, z + fz)) continue;
                // As the renderer draws it: centre of the face, half of it to the right
                const float wx = x + 0.5f + fx * 0.5f, wz = z + 0.5f + fz * 0.5f;
                const float rx = (float)-fz * 0.5f, rz = (float)fx * 0.5f;
                // An inner corner at an end (a wall across) darkens that end
                const int left_wall = !cz_empty(lv, x + fz, z - fx), right_wall = !cz_empty(lv, x - fz, z + fx);
                for (int a = 0; a < 3; ++a)
                    for (int h = 0; h < 3; ++h) {
                        float occlusion = h == 0 ? 0.74f : h == 1 ? 1.0f : 0.88f;
                        if ((a == 0 && left_wall) || (a == 2 && right_wall)) occlusion *= 0.78f;
                        const float px = wx + rx * (float)(a - 1), pz = wz + rz * (float)(a - 1);
                        // Rays from just inside the ends, not on a corner's edge
                        const float in = 0.12f * (float)(1 - a);
                        lm->wall[z][x][d][a][h] = cz_rgb_pack(cz_light_point(
                            lm, lv, px + rx * in, 0.5f * (float)h, pz + rz * in, (float)-fx, 0.0f, (float)-fz, occlusion));
                    }
            }
        }
}

cz_rgb cz_light_floor(const cz_lightmap* lm, float x, float z) {
    float fx = x * CZ_LSUB, fz = z * CZ_LSUB;
    fx = cz_clampf(fx, 0.0f, (float)(CZ_LGRID - 2));
    fz = cz_clampf(fz, 0.0f, (float)(CZ_LGRID - 2));
    const int i = cz_floori(fx), j = cz_floori(fz);
    const float tx = fx - (float)i, tz = fz - (float)j;
    const cz_rgb a = cz_rgb_unpack(lm->floor[j][i]), b = cz_rgb_unpack(lm->floor[j][i + 1]);
    const cz_rgb c = cz_rgb_unpack(lm->floor[j + 1][i]), d = cz_rgb_unpack(lm->floor[j + 1][i + 1]);
    cz_rgb o;
    o.r = (a.r * (1 - tx) + b.r * tx) * (1 - tz) + (c.r * (1 - tx) + d.r * tx) * tz;
    o.g = (a.g * (1 - tx) + b.g * tx) * (1 - tz) + (c.g * (1 - tx) + d.g * tx) * tz;
    o.b = (a.b * (1 - tx) + b.b * tx) * (1 - tz) + (c.b * (1 - tx) + d.b * tx) * tz;
    return o;
}
