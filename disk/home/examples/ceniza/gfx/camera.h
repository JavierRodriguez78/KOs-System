// Ceniza: where a frame is seen from: the player's eyes, or the title's turn.
#ifndef CZ_CAMERA_H
#define CZ_CAMERA_H

#include "../game/game.h"
#include "view.h"

typedef struct cz_cam {
    float x, y, z, yaw, pitch;
} cz_cam;

cz_cam cz_camera(const cz_game* g, const cz_view* v);

#endif
