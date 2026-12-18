// Ceniza: turns a game into triangles for <kos/gfx3d.h>. Four draw calls a
// frame: the world (walls, floors and ceilings, all from the atlas, tinted by
// the level's light: KOS_G3D_TEXTURE_MODULATE), the
// things in it (monsters, items, fireballs, sparks: boxes with vertex
// colours), the weapon in the player's hand, and the HUD. No pixel is
// written by hand, so the frame can stay in the 3D device.
#ifndef CZ_RENDER_H
#define CZ_RENDER_H

#include <kos/gfx3d.h>
#include "cz_game.h"
#include "cz_atlas.h"
#include "cz_light.h"

enum { CZ_SCREEN_TITLE = 0, CZ_SCREEN_PLAY, CZ_SCREEN_DEAD, CZ_SCREEN_WON };

typedef struct cz_view {
    uint32_t width, height;
    int screen;             // CZ_SCREEN_*
    float time;             // seconds since the program started: animations
    int fps;                // shown when > 0
    const char* renderer;   // "GPU" or "CPU", shown on the title screen
    int music;              // music on: shown on the title screen
    uint32_t (*clock_us)(void);   // optional: to time the frame (stats)
} cz_view;

typedef struct cz_render_stats {
    uint32_t cells, world_quads, thing_quads, hud_quads;
    uint32_t total_us, draw_us;   // with view->clock_us: the whole call, and the gfx3d calls in it
} cz_render_stats;

// Draws one frame into ctx (the atlas must be built). Returns KOS_GFX_OK or
// the first error of a gfx3d call (KOS_GFX_E_DEVICE_LOST among them)
int32_t cz_render_frame(kos_g3d_context_t* ctx, const cz_game* g, const kos_g3d_texture_t* atlas,
                        const cz_view* view, cz_render_stats* stats);

// Works out the light of a level (cz_light.h): a few hundred milliseconds in
// QEMU. cz_render_frame does it for a level it has not seen, but a program
// can call this first, while it loads
void cz_render_prepare(const cz_level* lv);

// The light worked out last (for the tests)
const cz_lightmap* cz_render_lightmap(void);

// Tests: the monsters' and the weapon's faces turned away from the eye are
// kept (1) instead of left out (0, the default): gfx3d drops them anyway
void cz_render_debug_keep_back(int on);

// Width in pixels of a text at a scale (for the tests and the layout)
int cz_text_width(const char* s, int scale);

// For the tests: the 24 vertices (6 faces of 4) of a white box. Returns 6
int cz_render_box_debug(kos_g3d_vertex_t out[24], float x, float y, float z, float hx, float hy, float hz, float yaw);

#endif
