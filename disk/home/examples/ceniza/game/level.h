// Ceniza: the level, a grid of cells read from text. Pure logic: parsing,
// collisions, rays through the grid and what the camera can see.
//
// One character per cell, one line per row (row 0 is the north edge, x grows
// to the east and z to the south). Cells outside the map are solid.
//
//   #  brick wall        =  metal wall        %  mossy stone wall
//   .  floor             X  exit (reach it to finish the level)
//   >  <  ^  v  player start, facing east, west, north, south (one, required)
//   r  rondador (melee)  c  centinela (shoots fireballs)
//   h  health            b  bullets           s  shells
//   S  shotgun           *  lamp (lights the cells around it)
//
// Anything after a ';' on a line is a comment; lines that are empty after
// that are ignored.
#ifndef CZ_LEVEL_H
#define CZ_LEVEL_H

#include "../core/common.h"

#define CZ_MAP_MAX     64
#define CZ_MAX_SPAWNS  160
#define CZ_LIGHT_MAX   3

enum { CZ_CELL_EMPTY = 0, CZ_CELL_BRICK = 1, CZ_CELL_METAL = 2, CZ_CELL_MOSS = 3 };
enum { CZ_FLOOR_NORMAL = 0, CZ_FLOOR_EXIT = 1 };

enum {
    CZ_SPAWN_RONDADOR = 0,
    CZ_SPAWN_CENTINELA,
    CZ_SPAWN_HEALTH,
    CZ_SPAWN_BULLETS,
    CZ_SPAWN_SHELLS,
    CZ_SPAWN_SHOTGUN,
    CZ_SPAWN_LAMP,
};

typedef struct cz_spawn {
    uint8_t type, x, z;
} cz_spawn;

typedef struct cz_level {
    int w, h;
    uint8_t cell[CZ_MAP_MAX][CZ_MAP_MAX];   // [z][x]: CZ_CELL_*, solid when not 0
    uint8_t floor[CZ_MAP_MAX][CZ_MAP_MAX];  // CZ_FLOOR_*
    uint8_t light[CZ_MAP_MAX][CZ_MAP_MAX];  // 0..CZ_LIGHT_MAX: extra light from lamps
    float start_x, start_z, start_yaw;
    int nspawns;
    cz_spawn spawns[CZ_MAX_SPAWNS];
} cz_level;

// Reads a level. Returns 0, or -1 with the reason in *why (and the line in
// *line, from 1, when it is about a line)
int cz_level_parse(cz_level* lv, const char* text, const char** why, int* line);

// 1 for a wall or a cell outside the map
int cz_level_solid(const cz_level* lv, int x, int z);

// Moves a circle of radius r (< 0.5) at (*x, *z) by (dx, dz), sliding along
// the walls it meets. A circle that starts clear stays clear
void cz_level_move(const cz_level* lv, float* x, float* z, float dx, float dz, float r);

// The first wall along a ray from (x, z) with unit direction (dx, dz):
// returns the distance to it, or maxd if there is none closer. *cx, *cz get
// the wall's cell (when not NULL)
float cz_level_ray(const cz_level* lv, float x, float z, float dx, float dz, float maxd, int* cx, int* cz);

// 1 when nothing solid is between the two points
int cz_level_los(const cz_level* lv, float x0, float z0, float x1, float z1);

// Marks in vis (1) the empty cells the camera at (x, z) facing yaw may see
// within half_fov radians on each side and maxd cells, by casting rays.
// Cells next to a marked one are marked too, so nothing pops in at the
// edges. Returns how many were marked
int cz_level_visible(const cz_level* lv, float x, float z, float yaw, float half_fov, float maxd,
                     uint8_t vis[CZ_MAP_MAX][CZ_MAP_MAX]);

#endif
