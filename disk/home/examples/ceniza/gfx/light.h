// Ceniza: the light of a level, worked out once when it is loaded.
//
// Every point the world's surfaces are drawn with gets a colour: a cold
// ambient, plus each lamp (warm) and each exit cell (green), dimmer with
// distance and with the angle the surface makes with them, and only as much
// as reaches it past the walls: rays to five points of the lamp, so shadows
// have soft edges. Corners, and the foot of the walls, are a little darker.
//
// The points are every half cell on the floor and the ceiling, and 3 x 3 on
// each wall face. The renderer gives them to gfx3d as vertex colours that
// tint the textures (KOS_G3D_TEXTURE_MODULATE), adds the lights that move
// (the muzzle flash, fireballs) and the fog, and splits a cell in four where
// its light changes sharply: at the edge of a shadow.
#ifndef CZ_LIGHT_H
#define CZ_LIGHT_H

#include "../game/level.h"

#define CZ_LSUB      2                              // samples per cell edge
#define CZ_LGRID     (CZ_MAP_MAX * CZ_LSUB + 1)
#define CZ_MAX_LIGHTS 96

// A colour of light: 1.0 shows a texture as it was painted
typedef struct cz_rgb {
    float r, g, b;
} cz_rgb;

typedef struct cz_lamp {
    float x, y, z;
    cz_rgb color;           // at full strength
    float radius;           // nothing beyond
} cz_lamp;

typedef struct cz_lightmap {
    // Floor (y = 0, facing up) and ceiling (y = 1, facing down), at
    // (i / CZ_LSUB, j / CZ_LSUB): [j][i], packed 0x00RRGGBB, 255 = 1.0
    uint32_t floor[CZ_LGRID][CZ_LGRID];
    uint32_t ceiling[CZ_LGRID][CZ_LGRID];
    // The wall on side d (0 +x, 1 -x, 2 +z, 3 -z) of the empty cell [z][x]:
    // [a][h], a from its left end to its right as seen from the cell, h from
    // the floor up (0, 0.5, 1)
    uint32_t wall[CZ_MAP_MAX][CZ_MAP_MAX][4][3][3];
    int nlamps;
    cz_lamp lamps[CZ_MAX_LIGHTS];
    uint32_t rays;          // line-of-sight rays cast to build it
} cz_lightmap;

// The four sides of a cell: the direction from its centre to the wall
extern const int cz_side_dx[4], cz_side_dz[4];

// Works out the light of a level (lamps from its '*' spawns, exit cells)
void cz_light_build(cz_lightmap* lm, const cz_level* lv);

// The light at a point and normal, as for the samples (0..1 and over)
cz_rgb cz_light_at_point(const cz_lightmap* lm, const cz_level* lv, float x, float y, float z, float nx, float ny,
                         float nz);

// The floor's light at (x, z), between the samples: for things standing there
cz_rgb cz_light_floor(const cz_lightmap* lm, float x, float z);

// Packing: 0x00RRGGBB from 0..1 (clamped) and back
uint32_t cz_rgb_pack(cz_rgb c);
cz_rgb cz_rgb_unpack(uint32_t c);

#endif
