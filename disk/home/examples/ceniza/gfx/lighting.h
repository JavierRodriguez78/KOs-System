// Ceniza: the light of a frame. The level's light is worked out once (light.h);
// here it gets the lights that move and the fog.
#ifndef CZ_LIGHTING_H
#define CZ_LIGHTING_H

#include "../game/game.h"
#include "camera.h"
#include "light.h"

#define CZ_MAX_DYN 8
#define CZ_FOG_LUT 2304

// The lights of this frame that move, and the camera the fog is measured from
typedef struct cz_frame_light {
    float x, y, z;
    int n;
    cz_lamp dyn[CZ_MAX_DYN];
} cz_frame_light;

extern cz_lightmap g_lm;                        // the level's own light
extern cz_frame_light g_fl;
extern int g_cam256[3];                         // the camera, in 1/256 of a cell
// The fog, by squared distance: index d^2 in quarters of a cell^2, 0..256
extern uint16_t g_fog_lut[CZ_FOG_LUT];

int cz_light_ready(const cz_level* lv);         // cz_render_prepare did this level last

// Starts a frame: the muzzle flash and the fireballs, seen from c
void cz_frame_lights(const cz_game* g, const cz_cam* c);

// Light from the lights that move, at a point facing n (n zero: from every side)
cz_rgb cz_dyn_light(cz_rgb c, float x, float y, float z, float nx, float ny, float nz);
// A vertex of the world: its light from the map, the lights that move, the fog
uint32_t cz_vertex_color(cz_rgb l, float x, float y, float z, float nx, float ny, float nz);
// The light a thing standing at (x, z) is drawn in
cz_rgb cz_thing_light(float x, float y, float z);

#endif
