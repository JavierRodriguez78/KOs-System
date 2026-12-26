#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
#include <kos/graphics_control.h>
int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    int argc=kos_argc();
    uint32_t op=kos_cursor_parse(argc,argc>1?kos_argv(1):0,argc>2?kos_argv(2):0);
    if(op==KOS_CURSOR_INVALID){kos_puts("Usage: cursor [crosshair|triangle --confirm]\n");return 1;}
    int32_t features=kos_user_media_features();
    if(features<0||!(features&KOS_USER_MEDIA_GFX)){kos_puts("cursor: graphical desktop unavailable (Ring 3)\n");return 2;}
    int32_t r=kos_user_media_call(KOS_SC_CURSOR_CONTROL,op,0,0);
    if(r==KOS_SC_E_ACCESS){kos_puts("cursor: access denied; root foreground confirmation required\n");return 2;}
    if(r==KOS_SC_E_UNSUPPORTED){kos_puts("cursor: hardware cursor does not support crosshair\n");return 2;}
    if(r<0){kos_puts("cursor: operation unavailable\n");return 2;}
    if(op==KOS_CURSOR_QUERY) {
        if(r!=KOS_CURSOR_CROSSHAIR&&r!=KOS_CURSOR_TRIANGLE)return 2;
        kos_printf("Cursor style: %s (Ring 3)\n",r==KOS_CURSOR_CROSSHAIR?"crosshair":"triangle");
    } else {
        if(r!=KOS_SC_OK)return 2;
        kos_printf("Cursor style set to %s (Ring 3)\n",op==KOS_CURSOR_CROSSHAIR?"crosshair":"triangle");
    }
    return 0;
}
