#include "pipe_catalog_app.h"
int main(void){
    if(!pipe_ring3())return 2;
    if(kos_argc()!=1){kos_puts("Usage: pipes\n");return 1;}
    kos_pipe_snapshot_t s={0};
    int32_t r=kos_user_media_call(KOS_SC_PIPE_CATALOG,KOS_PIPE_LIST,(uint32_t)(uintptr_t)&s,sizeof(s));
    if(r<0)return pipe_error("pipes",r);
    if(s.size!=sizeof(s)||s.count>KOS_PIPE_LIMIT)return 1;
    kos_printf("Own session pipes (Ring 3): %u/%u\n",s.count,KOS_PIPE_LIMIT);
    for(uint32_t i=0;i<s.count;++i)kos_printf("%s: %u bytes\n",s.entries[i].name,s.entries[i].capacity);
    return 0;
}
