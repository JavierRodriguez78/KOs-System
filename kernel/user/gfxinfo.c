#include "gfx_demo_runtime.h"
#include <kos/user_media.h>

int main(void) {
    uint16_t cs; __asm__ volatile("movw %%cs,%0":"=r"(cs));
    if((cs&3)!=3)return 2;
    if(kos_argc()!=1){kos_printf("Usage: gfxinfo\n");return 1;}
    kos_user_display_info_t info={0};
    int32_t r=kos_user_media_call(KOS_SC_DISPLAY_INFO,(uint32_t)(uintptr_t)&info,sizeof(info),0);
    if(r!=KOS_SC_OK||info.size!=sizeof(info)){kos_printf("gfxinfo: query failed\n");return 2;}
    if(!info.available){kos_printf("Framebuffer not available (Ring 3).\n");return 0;}
    kos_printf("Framebuffer: size=%ux%u bpp=%u type=RGB (Ring 3)\n",info.width,info.height,info.bpp);
    return 0;
}
