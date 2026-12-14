#ifndef FARO_FARO_UI_MENU_H
#define FARO_FARO_UI_MENU_H

#include "../game/game.h"

#define FARO_INTRO 0
#define FARO_MENU 1
#define FARO_HELP 2
#define FARO_PLAY 3
#define FARO_EXIT 4
#define FARO_INTRO_MS 1440
typedef struct { int screen,selected; unsigned elapsed; } FaroMenu;

void faro_menu_tick(FaroMenu *front,unsigned dt);
void faro_menu_key(FaroMenu *front,unsigned key,FaroGame *g);

#endif
