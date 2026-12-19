// Ceniza: walls, floors and ceilings in sight, and the shadows under things.
#ifndef CZ_WORLD_H
#define CZ_WORLD_H

#include "../game/game.h"
#include "camera.h"
#include "mesh.h"

#define CZ_MAX_QUADS 4096
#define CZ_FAR       40.0f

// The cells the camera sees this frame, set by cz_build_world
extern uint8_t g_vis[CZ_MAP_MAX][CZ_MAP_MAX];

// The world's quads, nearest first, in memory of its own. Returns how many
int cz_build_world(const cz_game* g, const cz_cam* c, float half_fov, cz_mesh* out, uint32_t* cells);

#endif
