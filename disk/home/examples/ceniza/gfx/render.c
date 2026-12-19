// Ceniza: the frame (see render.h)
#include "render.h"
#include "camera.h"
#include "hud.h"
#include "lighting.h"
#include "mesh.h"
#include "things.h"
#include "weapon.h"
#include "world.h"

#define CZ_NEAR      0.08f
#define CZ_FOV_Y_DEG 62

static kos_g3d_vertex_t g_things[CZ_MAX_QUADS * 4];
static kos_g3d_vertex_t g_weapon[CZ_WEAPON_QUADS * 4];
static kos_g3d_vertex_t g_hud[CZ_MAX_QUADS * 4];
static uint16_t g_index[CZ_MAX_QUADS * 6];
static int g_index_ready;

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
    if (!cz_light_ready(g->lv)) cz_render_prepare(g->lv);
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
