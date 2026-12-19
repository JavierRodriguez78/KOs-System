// Ceniza: every texture of the world in one 512x512 texture (an atlas), so
// a frame sets a single texture: the 3D device keeps only a few. Each kind of
// surface is painted at startup (no image files) as it looks in full light;
// the light of the level tints it (gfx/light.h, KOS_G3D_TEXTURE_MODULATE).
//
// The floor is painted in a block of 3 x 3 copies, its own in the middle:
// coordinates up to a cell beyond its edges still find floor. A shadow on the
// floor that crosses into the next cell matches the floor drawn there.
#ifndef CZ_ATLAS_H
#define CZ_ATLAS_H

#include "../core/common.h"

#define CZ_ATLAS_SIZE  512
#define CZ_TILE        64
#define CZ_TILES_ROW   (CZ_ATLAS_SIZE / CZ_TILE)
#define CZ_FOG_COLOR   0x0E0B10u

enum { CZ_TEX_BRICK = 0, CZ_TEX_METAL, CZ_TEX_MOSS, CZ_TEX_FLOOR, CZ_TEX_CEILING, CZ_TEX_EXIT, CZ_TEX_COUNT };

// Paints the atlas: CZ_ATLAS_SIZE * CZ_ATLAS_SIZE pixels, XRGB8888
void cz_atlas_build(uint32_t* pixels);

// The tile of a kind, in tiles from the top-left corner (the floor: the
// middle of its block)
void cz_atlas_tile(int kind, int* tx, int* ty);

// The texture coordinates of a tile (16.16, half a texel inside its edges)
void cz_atlas_uv(int kind, int32_t* u0, int32_t* v0, int32_t* u1, int32_t* v1);

// The floor at (fx, fz) cells from the corner of the cell it is drawn for,
// -1 <= fx, fz <= 2: one texel per 1/64 of a cell, continuous across cells
void cz_atlas_floor_uv(float fx, float fz, int32_t* u, int32_t* v);

#endif
