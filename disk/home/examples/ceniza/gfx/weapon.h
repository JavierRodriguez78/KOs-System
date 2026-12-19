// Ceniza: the weapon in the player's hand.
#ifndef CZ_WEAPON_H
#define CZ_WEAPON_H

#include "../game/game.h"
#include "mesh.h"

#define CZ_WEAPON_QUADS 1024

// In view space: x right, y up, -z ahead; the eye at the origin
void cz_build_weapon(const cz_game* g, cz_mesh* m);

#endif
