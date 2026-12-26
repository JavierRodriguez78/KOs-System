#include "gfx_demo_runtime.h"
#include <kos/user_pipe.h>
#include <kos/user_media.h>
static inline int pipe_ring3(void){uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));return (cs&3)==3;}
static inline int pipe_error(const char* command,int32_t r){
    const char* text=r==KOS_SC_E_EXISTS?"pipe already exists":
        r==KOS_SC_E_NOT_FOUND?"pipe not found":r==KOS_SC_E_CAPACITY?"pipe quota reached":
        r==KOS_SC_E_ACCESS?"access denied":r==KOS_SC_E_ARGUMENT?"invalid pipe request":"IPC unavailable";
    kos_printf("%s: %s\n",command,text);return 1;
}
