#ifndef FARO_FARO_GAME_GAME_H
#define FARO_FARO_GAME_GAME_H

#include "../config.h"

typedef struct { int x,y,w,h; } FaroBox;
typedef struct { int x,y; } FaroPoint;
typedef struct {
    int x,y,vx,vy,ground,left,right,jump,won,deaths,facing;
    unsigned tick, collected, defeated;
} FaroGame;

void faro_player_bounds(const FaroGame *g,FaroBox *out);
void faro_patrol_bounds(unsigned i,unsigned tick,FaroBox *out);
void faro_game_reset(FaroGame *g,int deaths);
void faro_game_update(FaroGame *g);

#endif
