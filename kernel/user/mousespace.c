#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
#include <kos/mouse_control.h>
int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    int n=kos_argc();
    kos_mouse_request_t r=kos_mouse_parse(n,n>1?kos_argv(1):0,n>2?kos_argv(2):0,n>3?kos_argv(3):0);
    if(r.op==KOS_MOUSE_INVALID){kos_puts("Usage: mousespace [auto | auto --confirm | width height --confirm]\n");return 1;}
    kos_mouse_info_t i={0};
    if(kos_user_media_call(KOS_SC_MOUSE_INFO,(uint32_t)&i,sizeof(i),0)!=0||
       i.size!=sizeof(i)||i.version!=KOS_MOUSE_INFO_VERSION||!(i.flags&KOS_MOUSE_GRAPHICS)){
        kos_puts("mousespace: graphical desktop unavailable (Ring 3)\n");return 2;
    }
    if(kos_mouse_mutation(r)) {
        int32_t result=kos_user_media_call(KOS_SC_MOUSE_CALIBRATE,r.op,r.w,r.h);
        if(result==KOS_SC_E_ACCESS){kos_puts("mousespace: access denied; root foreground confirmation required\n");return 2;}
        if(result==KOS_SC_E_ARGUMENT){kos_puts("mousespace: invalid dimensions for framebuffer\n");return 1;}
        if(result!=0){kos_puts("mousespace: calibration unavailable\n");return 2;}
        kos_puts("Mouse calibration updated for current session only\n");
        if(kos_user_media_call(KOS_SC_MOUSE_INFO,(uint32_t)&i,sizeof(i),0)!=0)return 2;
    }
    kos_printf("Mouse space: %ux%u (Ring 3)\n",i.logical_w,i.logical_h);
    kos_printf("Framebuffer: %ux%u\n",i.framebuffer_w,i.framebuffer_h);
    if(r.op==KOS_MOUSE_PREVIEW)kos_printf("Suggested: %ux%u (preview only)\n",i.suggested_w,i.suggested_h);
    return 0;
}
