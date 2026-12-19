// Ceniza: what is written over the picture: title, health, ammunition, messages.
#ifndef CZ_HUD_H
#define CZ_HUD_H

#include "../game/game.h"
#include "mesh.h"
#include "view.h"

typedef struct cz_hud {
    cz_mesh m;
    float sx, sy;           // NDC per pixel
} cz_hud;

void cz_build_hud(const cz_game* g, const cz_view* v, cz_hud* h);

#endif
