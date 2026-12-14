#include <string.h>
#include "scene.h"
#include "canvas.h"
#include "../game/level.h"

static void backdrop(int cam,unsigned t) {
    faro_blit(0,0,160,100,0,0,2,0,0);
    int scroll=cam/4%256;
    for(int x=-scroll;x<FARO_WIDTH;x+=256) faro_blit(0,100,128,40,x,104,2,0,1);
    scroll=(cam/2+(int)(t%2048)/8)%256;
    for(int x=-scroll;x<FARO_WIDTH;x+=256) faro_blit(0,140,128,40,x,154,2,0,0);
}
static void lighthouse(int x) { faro_blit(215,57,28,60,x,106,1,0,1); }
static void centered(int y,const char *label,int scale,uint32_t color) {
    int width=(int)strlen(label)*4*scale-scale;
    faro_text((FARO_WIDTH-width)/2,y,label,scale,color);
}
static void panel(int x,int y,int width,int height) {
    faro_fill(x+3,y+3,width,height,0x101833);
    faro_fill(x,y,width,height,0x29465a);
    faro_fill(x+1,y+1,width-2,height-2,0x192846);
    faro_fill(x,y,width,2,0x77a5a4);
}
static void gem(int x,int y,int collected) {
    if(collected) faro_blit(162,64,10,10,x-5,y-5,1,0,1);
    else { faro_fill(x-1,y-2,3,5,0x658692); faro_fill(x-2,y-1,5,3,0x658692); }
}
void faro_draw_game(const FaroGame *g,int focus) {
    FaroBox p,b;
    faro_player_bounds(g,&p);
    int cam=p.x-112;
    if(cam<0) cam=0;
    if(cam>FARO_LEVEL_WIDTH-FARO_WIDTH) cam=FARO_LEVEL_WIDTH-FARO_WIDTH;
    backdrop(cam,g->tick);
    for(unsigned i=0;i<FARO_COUNT(faro_terrain);++i) {
        const FaroBox *tile=&faro_terrain[i]; int x=tile->x-cam;
        if(x>=FARO_WIDTH || x+tile->w<=0) continue;
        for(int j=0;j<tile->w;j+=16) {
            int w=tile->w-j; if(w>16) w=16;
            int h=tile->h; if(h>16) h=16;
            faro_blit(160,0,w,h,x+j,tile->y,1,0,0);
            for(int k=16;k<tile->h;k+=16) {
                int hh=tile->h-k; if(hh>16) hh=16;
                faro_blit(176+16*((j/16+k/16)%2),0,w,hh,x+j,tile->y+k,1,0,0);
            }
        }
    }
    for(unsigned i=0;i<FARO_COUNT(faro_crystals);++i) if(!(g->collected&(1u<<i))) {
        int bob=(int)((g->tick/8+i)%4); if(bob>2) bob=4-bob;
        gem(faro_crystals[i].x-cam,faro_crystals[i].y-bob,1);
    }
    for(unsigned i=0;i<FARO_COUNT(faro_patrols);++i) if(!(g->defeated&(1u<<i))) {
        faro_patrol_bounds(i,g->tick,&b);
        faro_blit(160+16*(int)((g->tick/7+i)%2),43,16,16,b.x-cam-2,b.y-2,1,0,1);
    }
    lighthouse(859-cam);
    int sprite=!g->ground?2: (g->vx?(int)(g->tick/5%2)+1:0);
    faro_blit(160+sprite*16,20,16,20,p.x-cam-2,p.y-3,1,g->facing<0,1);
    faro_fill(0,0,FARO_WIDTH,21,0x11172b); faro_fill(0,20,FARO_WIDTH,1,0x596385);
    faro_text(7,7,"FARO DE BRUMA",1,0xf1f1f3);
    int n=0;
    for(unsigned i=0;i<FARO_COUNT(faro_crystals);++i) {
        int got=(g->collected&(1u<<i))!=0; n+=got;
        gem(137+(int)i*12,10,got);
    }
    faro_text(221,7,"ESC - MENU",1,0xa9d0d5);
    if(cam==0 && !g->won) faro_text(9,30,"FLECHAS - ESPACIO SALTA",1,0xc0c7e4);
    if(g->won || !focus) {
        panel(66,66,188,72);
        if(g->won) {
            centered(80,"FARO ENCENDIDO",2,0xffcc79);
            char total[]="CRISTALES: 0/6"; total[11]=(char)('0'+n);
            centered(103,total,1,0xf1f1f3);
            centered(119,"R - VOLVER A JUGAR",1,0xa9d0d5);
        } else centered(98,"EN PAUSA",2,0xf1f1f3);
    }
}
void faro_draw_menu(const FaroMenu *front,unsigned t) {
    backdrop(0,t);
    lighthouse(266);
    if(front->screen==FARO_INTRO) {
        panel(36,64,248,65);
        centered(76,"FARO DE BRUMA",3,0xffe5b3);
        centered(105,"COSTA DE BRUMA",1,0x86a1a1);
        faro_fill(78,116,(int)front->elapsed*164/FARO_INTRO_MS,2,0x77a5a4);
        centered(180,"INTRO - OMITIR",1,0xfff0d7);
    } else if(front->screen==FARO_HELP) {
        panel(42,38,236,133);
        centered(50,"CONTROLES",2,0xffe5b3);
        centered(77,"IZQUIERDA / DERECHA - MOVER",1,0xfff0d7);
        centered(94,"ESPACIO / ARRIBA - SALTAR",1,0xfff0d7);
        centered(111,"R - REINICIAR",1,0xfff0d7);
        centered(128,"ESC - MENU",1,0xfff0d7);
        centered(152,"INTRO O ESC - VOLVER",1,0x86a1a1);
    } else {
        panel(29,23,262,49);
        centered(34,"FARO DE BRUMA",3,0xffe5b3);
        centered(57,"ENCIENDE LA LUZ DE LA COSTA",1,0x86a1a1);
        panel(87,86,146,87);
        const char *label;
        for(int i=0;i<3;++i) {
            int y=93+i*24, active=i==front->selected;
            if(active) {
                faro_fill(92,y,136,18,0x335e70);
                faro_fill(92,y,2,18,0xf2bc76);
            }
            if(i==0) label="JUGAR"; else if(i==1) label="CONTROLES"; else label="SALIR";
            centered(y+6,label,1,active?0xffefa8:0xfff0d7);
        }
        centered(187,"FLECHAS - ELEGIR / INTRO - CONFIRMAR",1,0xfff0d7);
    }
}
