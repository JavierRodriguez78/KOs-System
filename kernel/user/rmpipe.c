#include "pipe_catalog_app.h"
int main(void){
    if(!pipe_ring3())return 2;
    kos_pipe_request_t r={0};r.size=sizeof(r);
    if(kos_argc()!=2||!kos_pipe_build_name(&r,kos_argv(1))){kos_puts("Usage: rmpipe NAME\n");return 1;}
    int32_t rc=kos_user_media_call(KOS_SC_PIPE_CATALOG,KOS_PIPE_REMOVE,(uint32_t)(uintptr_t)&r,sizeof(r));
    if(rc<0)return pipe_error("rmpipe",rc);
    kos_printf("Removed pipe: %s\n",r.name);return 0;
}
