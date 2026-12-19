// Ceniza: monsters, items, fireballs, sparks and the glow over the exit.
#ifndef CZ_THINGS_H
#define CZ_THINGS_H

#include "../game/game.h"
#include "mesh.h"
#include "view.h"

// Those in the cells cz_build_world found in sight
void cz_build_things(const cz_game* g, const cz_view* v, cz_mesh* m);

#endif
