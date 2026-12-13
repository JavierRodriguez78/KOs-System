/* Faro de Bruma. En el escritorio KOs: kcc faro.c, luego ./faro.
 * Flechas: mover. Espacio o Arriba: saltar. R: reiniciar. Esc: salir. */
#include <kos/gfx.h>
#ifdef __KOS__
#include <stdio.h>
#include <string.h>
#include <time.h>
#else
#include <lib/libc/net.h>
#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#define clock kos_uptime_ms
#define printf kos_printf
#endif

#define W 320
#define H 200
#define WORLD 896
#define FP 16
#define PW 12
#define PH 17
#define STEP 16
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct { int x,y,w,h; } Box;
typedef struct { int x,y; } Point;
typedef struct { int lo,hi,y; } Patrol;
typedef struct {
    int x,y,vx,vy,ground,left,right,jump,won,deaths;
    unsigned tick, gems, defeated;
} Game;

static const Box land[] = {
    {0,166,156,34},{192,166,144,34},{376,166,158,34},
    {580,166,135,34},{758,166,138,34},
    {85,133,44,10},{239,126,56,10},{408,129,43,10},{466,104,46,10},
    {611,127,57,10},{795,123,48,10}
};
static const Point gems[] = {{107,123},{264,116},{431,119},{490,94},{638,117},{818,113}};
static const Patrol patrols[] = {{207,320,154},{389,514,154},{598,699,154},{771,823,154}};
static uint32_t frame[W*H];

static int overlap(const Box *a, const Box *b) {
    return a->x<b->x+b->w && b->x<a->x+a->w && a->y<b->y+b->h && b->y<a->y+a->h;
}
static void box(Box *out,int x,int y,int w,int h) {
    out->x=x; out->y=y; out->w=w; out->h=h;
}
static void player(const Game *g,Box *out) { box(out,g->x/FP,g->y/FP,PW,PH); }
static void enemy(unsigned i,unsigned tick,Box *out) {
    const Patrol *p=&patrols[i];
    unsigned span=(unsigned)(p->hi-p->lo), t=(tick+i*67)/2%(span*2);
    box(out,p->lo+(int)(t<=span?t:2*span-t),p->y,12,12);
}
static void reset(Game *g,int deaths) {
    memset(g,0,sizeof *g);
    g->x=20*FP; g->y=(166-PH)*FP; g->ground=1; g->deaths=deaths;
}
static void update(Game *g) {
    if(g->won) return;
    ++g->tick;
    int dir=g->right-g->left, target=dir*45;
    if(g->vx<target) { g->vx+=8; if(g->vx>target) g->vx=target; }
    if(g->vx>target) { g->vx-=8; if(g->vx<target) g->vx=target; }
    if(g->jump && g->ground) g->vy=-110;
    g->jump=0;
    g->x+=g->vx;
    if(g->x<0) g->x=0;
    if(g->x>(WORLD-PW)*FP) g->x=(WORLD-PW)*FP;
    Box p,b;
    player(g,&p);
    for(unsigned i=0;i<COUNT(land);++i) if(overlap(&p,&land[i])) {
        if(g->vx>0) g->x=(land[i].x-PW)*FP;
        if(g->vx<0) g->x=(land[i].x+land[i].w)*FP;
        g->vx=0;
        player(g,&p);
    }
    int old_y=g->y, old_bottom=(g->y+PH*FP)/FP;
    g->vy+=7;
    if(g->vy>100) g->vy=100;
    g->y+=g->vy;
    g->ground=0;
    for(unsigned i=0;i<COUNT(land);++i) {
        const Box *tile=&land[i];
        if(g->x+PW*FP<=tile->x*FP || g->x>=(tile->x+tile->w)*FP) continue;
        int top=(tile->y-PH)*FP, bottom=(tile->y+tile->h)*FP;
        if(g->vy>0 && old_y<=top && g->y>=top) {
            g->y=top; g->ground=1; g->vy=0;
        } else if(g->vy<0 && old_y>=bottom && g->y<=bottom) {
            g->y=bottom; g->vy=0;
        }
    }
    player(g,&p);
    if(p.y>H+8) { reset(g,g->deaths+1); return; }
    for(unsigned i=0;i<COUNT(patrols);++i) {
        enemy(i,g->tick,&b);
        if((g->defeated&(1u<<i)) || !overlap(&p,&b)) continue;
        if(g->vy>0 && old_bottom<=b.y) {
            g->defeated|=1u<<i; g->y=(b.y-PH)*FP; g->vy=-75;
            player(g,&p);
        } else { reset(g,g->deaths+1); return; }
    }
    for(unsigned i=0;i<COUNT(gems);++i) {
        box(&b,gems[i].x-4,gems[i].y-4,9,9);
        if(overlap(&p,&b)) g->gems|=1u<<i;
    }
    box(&b,863,127,21,39);
    if(overlap(&p,&b)) g->won=1;
}

static void rect(int x,int y,int w,int h,uint32_t c) {
    int x1=x+w,y1=y+h;
    if(x<0) x=0;
    if(y<0) y=0;
    if(x1>W) x1=W;
    if(y1>H) y1=H;
    if(x>=x1 || y>=y1) return;
    for(int j=y;j<y1;++j)
        for(int i=x;i<x1;++i) frame[j*W+i]=c;
}

/* Tiny 3x5 font: original bitmap lettering, no external assets. */
static const char alphabet[]="0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ:/-";
static const uint16_t glyphs[]={
    0x7b6f,0x2c97,0x73e7,0x73cf,0x5bc9,0x79cf,0x79ef,0x7249,0x7bef,0x7bcf,
    0x2bed,0x6bae,0x7927,0x6b6e,0x79e7,0x79e4,0x796f,0x5bed,0x7497,0x124e,
    0x5bad,0x4927,0x5fed,0x5ffd,0x2b6a,0x7be4,0x2b7b,0x7bed,0x79cf,0x7492,
    0x5b6f,0x5b6a,0x5bfd,0x5aad,0x5a92,0x72a7,0x0410,0x12a4,0x01c0
};
static void text_at(int x,int y,const char *s,int scale,uint32_t col) {
    for(;*s;++s,x+=4*scale) {
        unsigned n=0;
        while(alphabet[n] && alphabet[n]!=*s) ++n;
        if(!alphabet[n]) continue;
        for(int i=0;i<15;++i)
            if(glyphs[n]&(1u<<(14-i))) rect(x+i%3*scale,y+i/3*scale,scale,scale,col);
    }
}
static void gem(int x,int y,uint32_t c) {
    rect(x-1,y-4,3,9,c); rect(x-4,y-1,9,3,c); rect(x-2,y-2,5,5,c);
    rect(x-1,y-2,2,2,0xffffed);
}
static void draw(const Game *g,int focus) {
    Box p,b;
    player(g,&p);
    int cam=p.x-112;
    if(cam<0) cam=0;
    if(cam>WORLD-W) cam=WORLD-W;
    rect(0,0,W,H,0x161b38);
    rect(0,62,W,106,0x252951);
    rect(0,117,W,49,0x353964);
    for(int i=0;i<38;++i) {
        int x=(i*67+23-cam/4+640)%W,y=32+(i*29)%82;
        rect(x,y,(i%7==0)?2:1,1,0x9ca7d2);
    }
    rect(251-cam/8,43,23,23,0xffd18c);
    rect(255-cam/8,39,15,31,0xffd18c);
    for(int i=0;i<7;++i) {
        int x=i*58-cam/6-21, y=113+(i*13)%26;
        rect(x+9,y,41,62,0x434874); rect(x,y+12,58,51,0x434874);
    }
    rect(0,177,W,23,0x232844);
    for(int i=0;i<W;i+=9) rect(i,180+(i%4),6,1,0x61668d);
    for(unsigned i=0;i<COUNT(land);++i) {
        const Box *tile=&land[i]; int x=tile->x-cam;
        rect(x,tile->y,tile->w,tile->h,0x5b3e62); rect(x,tile->y,tile->w,3,0x7ce0be);
        rect(x,tile->y+3,tile->w,2,0x439c9b);
        for(int j=5;j+4<tile->w;j+=12) rect(x+j,tile->y+7,4,2,0x906381);
    }
    for(unsigned i=0;i<COUNT(gems);++i) if(!(g->gems&(1u<<i)))
        gem(gems[i].x-cam,gems[i].y,0xffbd63);
    for(unsigned i=0;i<COUNT(patrols);++i) if(!(g->defeated&(1u<<i))) {
        enemy(i,g->tick,&b); int x=b.x-cam;
        rect(x+2,b.y,8,2,0xb6a6ff); rect(x,b.y+2,12,8,0xa48ad7);
        rect(x+3,b.y+4,2,2,0x252344); rect(x+7,b.y+4,2,2,0x252344);
        rect(x+1,b.y+10,3,2,0x71579c); rect(x+8,b.y+10,3,2,0x71579c);
    }
    int door=863-cam;
    rect(door,127,21,39,0x6cb7b6); rect(door+4,134,13,32,0x20243f);
    rect(door-2,125,25,4,0xffcc79); rect(door+13,148,2,2,0xffcc79);
    int x=p.x-cam, y=p.y, feet=(g->ground && g->vx && g->tick/5%2)?2:0;
    rect(x+2,y,8,8,0xffcc79); rect(x+1,y+3,10,5,0xffcc79);
    rect(x+4,y+3,5,2,0x163448); rect(x+1,y+8,10,6,0x52d2c8);
    rect(x+2,y+14,3,3-feet,0xeeeef1); rect(x+7,y+14,3,1+feet,0xeeeef1);
    rect(0,0,W,21,0x11172b); rect(0,20,W,1,0x596385);
    text_at(7,7,"FARO DE BRUMA",1,0xf1f1f3);
    int n=0;
    for(unsigned i=0;i<COUNT(gems);++i) { int got=(g->gems&(1u<<i))!=0; n+=got; gem(137+(int)i*12,10,got?0xffbd63:0x626482); }
    text_at(221,7,"ESC - SALIR",1,0xa9d0d5);
    if(cam==0 && !g->won) text_at(9,30,"FLECHAS - ESPACIO SALTA",1,0xc0c7e4);
    if(g->won || !focus) {
        rect(66,66,188,72,0x0d1529); rect(66,66,188,2,0x7ce0be);
        if(g->won) {
            text_at(94,80,"FARO ENCENDIDO",2,0xffcc79);
            char total[]="CRISTALES: 0/6"; total[11]=(char)('0'+n);
            text_at(132,103,total,1,0xf1f1f3);
            text_at(113,119,"R - VOLVER A JUGAR",1,0xa9d0d5);
        } else text_at(120,98,"EN PAUSA",2,0xf1f1f3);
    }
}

#ifndef FARO_TEST
int main(void) {
    kos_gfx_window_desc_t desc;
    memset(&desc,0,sizeof desc);
    desc.struct_size=sizeof desc;
    desc.abi_version=KOS_GFX_ABI_VERSION;
    desc.width=W; desc.height=H; desc.format=KOS_GFX_FORMAT_XRGB8888;
    memcpy(desc.title,"Faro de Bruma",sizeof "Faro de Bruma");
    kos_gfx_surface_t surface;
    surface.struct_size=sizeof surface;
    surface.format=KOS_GFX_FORMAT_XRGB8888;
    surface.width=W; surface.height=H; surface.stride=W*4;
    surface.length=sizeof frame; surface.pixels=frame;
    kos_gfx_window_t win=KOS_GFX_NO_WINDOW;
    int32_t rc=kos_gfx_open(&desc,&win);
    if(rc!=KOS_GFX_OK) { printf("faro: needs a graphical window (error %d)\n",rc); return 1; }
    Game g; reset(&g,0);
    uint32_t last=(uint32_t)clock(),acc=0;
    int focus=1,dirty=1,quit=0;
    while(!quit) {
        kos_gfx_event_t ev;
        rc=kos_gfx_next_event(win,&ev,STEP);
        for(int i=0;rc>0 && i<64;++i) {
            const int down=ev.type==KOS_GFX_EVENT_KEY_DOWN;
            if(ev.type==KOS_GFX_EVENT_CLOSE || (down && ev.key==KOS_GFX_KEY_ESCAPE)) { quit=1; break; }
            if(ev.type==KOS_GFX_EVENT_FOCUS_IN) { focus=1; dirty=1; acc=0; }
            if(ev.type==KOS_GFX_EVENT_FOCUS_OUT) { focus=0; g.left=g.right=g.jump=0; dirty=1; acc=0; }
            if(focus && (down || ev.type==KOS_GFX_EVENT_KEY_UP)) {
                if(ev.key==KOS_GFX_KEY_LEFT) g.left=down;
                if(ev.key==KOS_GFX_KEY_RIGHT) g.right=down;
                if(down && !(ev.flags&KOS_GFX_EVF_REPEAT)) {
                    if(ev.key==KOS_GFX_KEY_SPACE || ev.key==KOS_GFX_KEY_UP) g.jump=1;
                    if(ev.key=='r') { reset(&g,0); dirty=1; }
                }
            }
            if(i<63) rc=kos_gfx_next_event(win,&ev,0);
        }
        if(rc<0 || quit) break;
        uint32_t now=(uint32_t)clock(),dt=now-last; last=now;
        if(focus && !g.won) {
            acc+=dt>64?64:dt;
            while(acc>=STEP) { update(&g); acc-=STEP; dirty=1; }
        }
        if(dirty) {
            draw(&g,focus); rc=kos_gfx_present(win,&surface); dirty=0;
            if(rc!=KOS_GFX_OK) break;
        }
    }
    kos_gfx_close(win);
    if(rc<0) { printf("faro: graphics error %d\n",rc); return 1; }
    return 0;
}
#endif
