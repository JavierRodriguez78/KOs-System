#include <kos/gfx.h>
#include "run.h"
#include "../gfx/scene.h"
#include "../gfx/canvas.h"
#include "../gfx/atlas.h"

#if defined(__KOS__) || defined(FARO_HOST_TEST)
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

int faro_run(void) {
    if(!faro_atlas_load(FARO_ART_PATH) && !faro_atlas_load(FARO_ART_FALLBACK)) {
        printf("faro: missing or invalid texture atlas: %s\n",FARO_ART_PATH);
        return 1;
    }
    kos_gfx_window_desc_t desc;
    memset(&desc,0,sizeof desc);
    desc.struct_size=sizeof desc;
    desc.abi_version=KOS_GFX_ABI_VERSION;
    desc.width=FARO_WIDTH; desc.height=FARO_HEIGHT; desc.format=KOS_GFX_FORMAT_XRGB8888;
    memcpy(desc.title,"Faro de Bruma",sizeof "Faro de Bruma");
    kos_gfx_surface_t surface;
    surface.struct_size=sizeof surface;
    surface.format=KOS_GFX_FORMAT_XRGB8888;
    surface.width=FARO_WIDTH; surface.height=FARO_HEIGHT; surface.stride=FARO_WIDTH*4;
    surface.length=FARO_WIDTH*FARO_HEIGHT*sizeof(uint32_t); surface.pixels=faro_pixels();
    kos_gfx_window_t win=KOS_GFX_NO_WINDOW;
    int32_t rc=kos_gfx_open(&desc,&win);
    if(rc!=KOS_GFX_OK) { printf("faro: needs a graphical window (error %d)\n",rc); return 1; }
    FaroGame g; faro_game_reset(&g,0);
    FaroMenu front; memset(&front,0,sizeof front);
    uint32_t last=(uint32_t)clock(),acc=0,scene=0;
    int focus=1,dirty=0;
    faro_draw_menu(&front,0);
    rc=kos_gfx_present(win,&surface);
    while(front.screen!=FARO_EXIT && rc>=0) {
        kos_gfx_event_t ev;
        rc=kos_gfx_next_event(win,&ev,FARO_STEP_MS);
        for(int i=0;rc>0 && i<64;++i) {
            const int down=ev.type==KOS_GFX_EVENT_KEY_DOWN;
            if(ev.type==KOS_GFX_EVENT_CLOSE) { front.screen=FARO_EXIT; break; }
            if(ev.type==KOS_GFX_EVENT_FOCUS_IN) { focus=1; dirty=1; acc=0; }
            if(ev.type==KOS_GFX_EVENT_FOCUS_OUT) { focus=0; g.left=g.right=g.jump=0; dirty=1; acc=0; }
            if(focus && (down || ev.type==KOS_GFX_EVENT_KEY_UP)) {
                if(front.screen==FARO_PLAY && ev.key==KOS_GFX_KEY_LEFT) g.left=down;
                if(front.screen==FARO_PLAY && ev.key==KOS_GFX_KEY_RIGHT) g.right=down;
                if(down && !(ev.flags&KOS_GFX_EVF_REPEAT)) {
                    faro_menu_key(&front,ev.key,&g);
                    dirty=1;
                }
            }
            if(i<63) rc=kos_gfx_next_event(win,&ev,0);
        }
        if(rc<0 || front.screen==FARO_EXIT) break;
        uint32_t now=(uint32_t)clock(),dt=now-last; last=now;
        if(dt>64) dt=64;
        if(focus && front.screen==FARO_PLAY && !g.won) {
            acc+=dt;
            while(acc>=FARO_STEP_MS) { faro_game_update(&g); acc-=FARO_STEP_MS; dirty=1; }
        } else {
            acc=0;
            if(focus && front.screen!=FARO_PLAY) {
                unsigned prior=scene/64;
                scene+=dt;
                faro_menu_tick(&front,dt);
                if(prior!=scene/64) dirty=1;
            }
        }
        if(dirty) {
            if(front.screen==FARO_PLAY) faro_draw_game(&g,focus);
            else faro_draw_menu(&front,scene/FARO_STEP_MS);
            rc=kos_gfx_present(win,&surface);
            dirty=0;
            if(rc!=KOS_GFX_OK) break;
        }
    }
    kos_gfx_close(win);
    if(rc<0) { printf("faro: graphics error %d\n",rc); return 1; }
    return 0;
}
