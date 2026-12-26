#pragma once
#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
static inline int graphics_preview(const char* name,const char* title,
                                   uint32_t w,uint32_t h,uint32_t* pixels) {
    int32_t features=kos_user_media_features();
    if(features<0||!(features&KOS_USER_MEDIA_GFX)) {
        kos_printf("%s: graphical desktop unavailable (Ring 3)\n",name);return 2;
    }
    kos_gfx_window_desc_t desc={0};
    desc.struct_size=sizeof(desc);desc.abi_version=KOS_GFX_ABI_VERSION;
    desc.width=w;desc.height=h;desc.format=KOS_GFX_FORMAT_XRGB8888;
    for(unsigned i=0;i+1<sizeof(desc.title)&&title[i];++i)desc.title[i]=title[i];
    kos_gfx_window_t window=0;
    if(kos_gfx_open(&desc,&window)!=KOS_GFX_OK){kos_printf("%s: window unavailable\n",name);return 2;}
    const kos_gfx_surface_t frame={sizeof(frame),KOS_GFX_FORMAT_XRGB8888,w,h,w*4u,w*h*4u,pixels};
    int failed=kos_gfx_present(window,&frame)!=KOS_GFX_OK;
    if(!failed) {
        kos_printf("%s: private window %u (Ring 3); Esc or close quits\n",name,window);
        for(;;) {
            kos_gfx_event_t ev;int32_t r=kos_gfx_next_event(window,&ev,0);
            if(r<0){failed=1;break;}
            if(r>0&&(ev.type==KOS_GFX_EVENT_CLOSE||
                     (ev.type==KOS_GFX_EVENT_KEY_DOWN&&ev.key==KOS_GFX_KEY_ESCAPE)))break;
            if(kos_user_media_call(KOS_SC_SLEEP_TICKS,2,0,0)!=KOS_SC_OK){failed=1;break;}
        }
    }
    if(kos_gfx_close(window)!=KOS_GFX_OK)failed=1;
    kos_printf("%s: %s (Ring 3)\n",name,failed?"stopped with error":"closed cleanly");
    return failed?2:0;
}
static inline int graphics_ring3(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));return (cs&3)==3;
}
