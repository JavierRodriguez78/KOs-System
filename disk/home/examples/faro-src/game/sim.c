#include <string.h>
#include "level.h"

static int overlap(const FaroBox *a, const FaroBox *b) {
    return a->x<b->x+b->w && b->x<a->x+a->w && a->y<b->y+b->h && b->y<a->y+a->h;
}
static void box(FaroBox *out,int x,int y,int w,int h) {
    out->x=x; out->y=y; out->w=w; out->h=h;
}
void faro_player_bounds(const FaroGame *g,FaroBox *out) { box(out,g->x/FARO_FP,g->y/FARO_FP,FARO_PLAYER_WIDTH,FARO_PLAYER_HEIGHT); }
void faro_patrol_bounds(unsigned i,unsigned tick,FaroBox *out) {
    const FaroPatrol *p=&faro_patrols[i];
    unsigned span=(unsigned)(p->hi-p->lo), t=(tick+i*67)/2%(span*2);
    box(out,p->lo+(int)(t<=span?t:2*span-t),p->y,12,12);
}
void faro_game_reset(FaroGame *g,int deaths) {
    memset(g,0,sizeof *g);
    g->x=20*FARO_FP; g->y=(166-FARO_PLAYER_HEIGHT)*FARO_FP; g->ground=1; g->deaths=deaths; g->facing=1;
}
void faro_game_update(FaroGame *g) {
    if(g->won) return;
    ++g->tick;
    int dir=g->right-g->left, target=dir*45;
    if(dir) g->facing=dir;
    if(g->vx<target) { g->vx+=8; if(g->vx>target) g->vx=target; }
    if(g->vx>target) { g->vx-=8; if(g->vx<target) g->vx=target; }
    if(g->jump && g->ground) g->vy=-110;
    g->jump=0;
    g->x+=g->vx;
    if(g->x<0) g->x=0;
    if(g->x>(FARO_LEVEL_WIDTH-FARO_PLAYER_WIDTH)*FARO_FP) g->x=(FARO_LEVEL_WIDTH-FARO_PLAYER_WIDTH)*FARO_FP;
    FaroBox p,b;
    faro_player_bounds(g,&p);
    for(unsigned i=0;i<FARO_COUNT(faro_terrain);++i) if(overlap(&p,&faro_terrain[i])) {
        if(g->vx>0) g->x=(faro_terrain[i].x-FARO_PLAYER_WIDTH)*FARO_FP;
        if(g->vx<0) g->x=(faro_terrain[i].x+faro_terrain[i].w)*FARO_FP;
        g->vx=0;
        faro_player_bounds(g,&p);
    }
    int old_y=g->y, old_bottom=(g->y+FARO_PLAYER_HEIGHT*FARO_FP)/FARO_FP;
    g->vy+=7;
    if(g->vy>100) g->vy=100;
    g->y+=g->vy;
    g->ground=0;
    for(unsigned i=0;i<FARO_COUNT(faro_terrain);++i) {
        const FaroBox *tile=&faro_terrain[i];
        if(g->x+FARO_PLAYER_WIDTH*FARO_FP<=tile->x*FARO_FP || g->x>=(tile->x+tile->w)*FARO_FP) continue;
        int top=(tile->y-FARO_PLAYER_HEIGHT)*FARO_FP, bottom=(tile->y+tile->h)*FARO_FP;
        if(g->vy>0 && old_y<=top && g->y>=top) {
            g->y=top; g->ground=1; g->vy=0;
        } else if(g->vy<0 && old_y>=bottom && g->y<=bottom) {
            g->y=bottom; g->vy=0;
        }
    }
    faro_player_bounds(g,&p);
    if(p.y>FARO_HEIGHT+8) { faro_game_reset(g,g->deaths+1); return; }
    for(unsigned i=0;i<FARO_COUNT(faro_patrols);++i) {
        faro_patrol_bounds(i,g->tick,&b);
        if((g->defeated&(1u<<i)) || !overlap(&p,&b)) continue;
        if(g->vy>0 && old_bottom<=b.y) {
            g->defeated|=1u<<i; g->y=(b.y-FARO_PLAYER_HEIGHT)*FARO_FP; g->vy=-75;
            faro_player_bounds(g,&p);
        } else { faro_game_reset(g,g->deaths+1); return; }
    }
    for(unsigned i=0;i<FARO_COUNT(faro_crystals);++i) {
        box(&b,faro_crystals[i].x-4,faro_crystals[i].y-4,9,9);
        if(overlap(&p,&b)) g->collected|=1u<<i;
    }
    box(&b,863,127,21,39);
    if(overlap(&p,&b)) g->won=1;
}
