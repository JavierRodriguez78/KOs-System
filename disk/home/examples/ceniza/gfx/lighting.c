// Ceniza: the light and the fog of a frame (see lighting.h)
#include "lighting.h"
#include "render.h"

#define CZ_FOG_START 3.5f
#define CZ_FOG_END   23.0f

cz_lightmap g_lm;
uint16_t g_fog_lut[CZ_FOG_LUT];
int g_cam256[3];
static const cz_level* g_lm_level;

cz_frame_light g_fl;

int cz_light_ready(const cz_level* lv) { return lv == g_lm_level; }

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
void cz_frame_lights(const cz_game* g, const cz_cam* c) {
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
cz_rgb cz_dyn_light(cz_rgb c, float x, float y, float z, float nx, float ny, float nz) {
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
uint32_t cz_vertex_color(cz_rgb l, float x, float y, float z, float nx, float ny, float nz) {
    l = cz_dyn_light(l, x, y, z, nx, ny, nz);
    const float f = cz_fog(x, y, z);
    l.r *= f;
    l.g *= f;
    l.b *= f;
    return cz_rgb_pack(l);
}

// The light a thing standing at (x, z) is drawn in: the floor's there, a
// little brighter (it is closer to the lamps), the lights that move, the fog
cz_rgb cz_thing_light(float x, float y, float z) {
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
