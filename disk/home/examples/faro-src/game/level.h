#ifndef FARO_FARO_GAME_LEVEL_H
#define FARO_FARO_GAME_LEVEL_H

#include "game.h"

#define FARO_TERRAIN_COUNT 11
#define FARO_CRYSTAL_COUNT 6
#define FARO_PATROL_COUNT 4

typedef struct { int lo,hi,y; } FaroPatrol;
extern const FaroBox faro_terrain[FARO_TERRAIN_COUNT];
extern const FaroPoint faro_crystals[FARO_CRYSTAL_COUNT];
extern const FaroPatrol faro_patrols[FARO_PATROL_COUNT];

#endif
