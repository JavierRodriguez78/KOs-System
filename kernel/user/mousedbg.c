#include "gfx_demo_runtime.h"
#include <kos/user_media.h>
#include <kos/mouse_control.h>
int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    int argc=kos_argc();
    if(argc!=1) {
        kos_puts("Usage: mousedbg (read-only; raw byte dumps disabled)\n");
        return 1;
    }
    kos_mouse_info_t i={0};
    if(kos_user_media_call(KOS_SC_MOUSE_INFO,(uint32_t)&i,sizeof(i),0)!=0||
       i.size!=sizeof(i)||i.version!=KOS_MOUSE_INFO_VERSION){kos_puts("mousedbg: unavailable\n");return 2;}
    kos_printf("Mouse driver: %s (Ring 3)\n",i.flags&KOS_MOUSE_PRESENT?"present":"unavailable");
    kos_printf("Mode: %s; wheel: %s\n",i.flags&KOS_MOUSE_ABSOLUTE?"absolute":"relative",i.flags&KOS_MOUSE_WHEEL?"yes":"no");
    kos_puts("Raw byte dumps disabled; no input events or positions exposed\n");
    return 0;
}
