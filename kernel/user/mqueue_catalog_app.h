#include "gfx_demo_runtime.h"
#include <kos/user_mqueue.h>
#include <kos/user_media.h>
static inline int mq_ring3(void){uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));return (cs&3)==3;}
static inline int mq_error(const char* command,int32_t r){
    const char* text=r==KOS_SC_E_EXISTS?"queue already exists":
        r==KOS_SC_E_NOT_FOUND?"queue not found":r==KOS_SC_E_CAPACITY?"queue quota reached":
        r==KOS_SC_E_ACCESS?"access denied":r==KOS_SC_E_ARGUMENT?"invalid queue request":
        r==KOS_SC_E_AGAIN?"queue full or no matching message":r==KOS_SC_E_TOO_LONG?"message too large":"IPC unavailable";
    kos_printf("%s: %s\n",command,text);return 1;
}
