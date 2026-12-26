#include "pipe_catalog_app.h"
int main(void){
    if(!pipe_ring3())return 2;
    kos_pipe_request_t r={0};r.size=sizeof(r);r.capacity=KOS_PIPE_DEFAULT_CAPACITY;
    int argc=kos_argc();
    if(argc<2||argc>3||!kos_pipe_build_name(&r,kos_argv(1))||
       (argc==3&&!kos_pipe_parse_capacity(kos_argv(2),&r.capacity))){
        kos_puts("Usage: mkpipe NAME [256..8192 bytes]\n");return 1;
    }
    int32_t rc=kos_user_media_call(KOS_SC_PIPE_CATALOG,KOS_PIPE_CREATE,(uint32_t)(uintptr_t)&r,sizeof(r));
    if(rc<0)return pipe_error("mkpipe",rc);
    kos_printf("Created pipe: %s (%u bytes)\n",r.name,r.capacity);return 0;
}
