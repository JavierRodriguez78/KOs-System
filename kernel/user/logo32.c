#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
#include "presentation_logo_generated.h"
#define W (KOS_PRESENT_LOGO_W+24u)
#define H (KOS_PRESENT_LOGO_H+24u)
_Static_assert(W<=KOS_USER_GFX_WIDTH && H<=KOS_USER_GFX_HEIGHT,"bounded logo surface");
static uint32_t surface[W*H];

int main(void) {
    uint16_t cs; __asm__ volatile("movw %%cs,%0":"=r"(cs));
    if((cs&3)!=3)return 2;
    if(kos_argc()!=1){kos_printf("Usage: logo32\n");return 1;}
    int32_t features=kos_user_media_features();
    if(features<0 || !(features&KOS_USER_MEDIA_GFX)){
        kos_puts("logo32: graphical desktop unavailable; text logo follows (Ring 3)\n");
        kos_puts(kos_present_logo_text);
        return 0;
    }
    kos_gfx_window_desc_t desc={0};
    desc.struct_size=sizeof(desc);desc.abi_version=KOS_GFX_ABI_VERSION;
    desc.width=W;desc.height=H;desc.format=KOS_GFX_FORMAT_XRGB8888;
    memcpy(desc.title,"KOs Logo",9);
    kos_gfx_window_t window=0;
    if(kos_gfx_open(&desc,&window)!=KOS_GFX_OK){kos_puts("logo32: window unavailable\n");return 2;}
    for(uint32_t i=0;i<W*H;++i)surface[i]=KOS_PRESENT_LOGO_BG;
    for(uint32_t y=0;y<KOS_PRESENT_LOGO_H;++y)
        for(uint32_t x=0;x<KOS_PRESENT_LOGO_W;++x)
            surface[(y+12u)*W+x+12u]=kos_present_logo_pixels[y*KOS_PRESENT_LOGO_W+x];
    const kos_gfx_surface_t frame={sizeof(frame),KOS_GFX_FORMAT_XRGB8888,W,H,W*4u,sizeof(surface),surface};
    int failure=kos_gfx_present(window,&frame)!=KOS_GFX_OK;
    if(!failure) {
        kos_printf("logo32: private window %u (Ring 3); Esc or close quits\n",window);
        for(;;) {
            kos_gfx_event_t ev;
            int32_t r=kos_gfx_next_event(window,&ev,0);
            if(r<0){failure=1;break;}
            if(r>0&&(ev.type==KOS_GFX_EVENT_CLOSE||
                     (ev.type==KOS_GFX_EVENT_KEY_DOWN&&ev.key==KOS_GFX_KEY_ESCAPE)))break;
            if(kos_user_media_call(KOS_SC_SLEEP_TICKS,2,0,0)!=KOS_SC_OK){failure=1;break;}
        }
    }
    if(kos_gfx_close(window)!=KOS_GFX_OK)failure=1;
    kos_puts(failure?"logo32: stopped with error\n":"logo32: closed cleanly (Ring 3)\n");
    return failure?2:0;
}
