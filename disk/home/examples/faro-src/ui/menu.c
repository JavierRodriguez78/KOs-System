#include <kos/gfx.h>
#include "menu.h"

void faro_menu_tick(FaroMenu *front,unsigned dt) {
    if(front->screen==FARO_INTRO) {
        front->elapsed+=dt;
        if(front->elapsed>=FARO_INTRO_MS) front->screen=FARO_MENU;
    }
}
void faro_menu_key(FaroMenu *front,unsigned key,FaroGame *g) {
    int accept=key==KOS_GFX_KEY_ENTER || key==KOS_GFX_KEY_SPACE;
    if(front->screen==FARO_INTRO) {
        if(accept || key==KOS_GFX_KEY_ESCAPE) front->screen=FARO_MENU;
    } else if(front->screen==FARO_MENU) {
        if(key==KOS_GFX_KEY_UP) front->selected=(front->selected+2)%3;
        if(key==KOS_GFX_KEY_DOWN) front->selected=(front->selected+1)%3;
        if(key==KOS_GFX_KEY_ESCAPE) front->screen=FARO_EXIT;
        if(accept) {
            if(front->selected==0) { faro_game_reset(g,0); front->screen=FARO_PLAY; }
            if(front->selected==1) front->screen=FARO_HELP;
            if(front->selected==2) front->screen=FARO_EXIT;
        }
    } else if(front->screen==FARO_HELP) {
        if(accept || key==KOS_GFX_KEY_ESCAPE) front->screen=FARO_MENU;
    } else if(front->screen==FARO_PLAY) {
        if(key==KOS_GFX_KEY_ESCAPE) {
            front->selected=0; front->screen=FARO_MENU;
            g->left=g->right=g->jump=0;
        }
        if(key=='r' || key=='R') faro_game_reset(g,0);
        if(key==KOS_GFX_KEY_UP || key==KOS_GFX_KEY_SPACE) g->jump=1;
    }
}
