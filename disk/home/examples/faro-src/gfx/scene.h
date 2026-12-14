#ifndef FARO_FARO_GFX_SCENE_H
#define FARO_FARO_GFX_SCENE_H

#include "../game/game.h"
#include "../ui/menu.h"

void faro_draw_game(const FaroGame *g,int focus);
void faro_draw_menu(const FaroMenu *front,unsigned tick);

#endif
