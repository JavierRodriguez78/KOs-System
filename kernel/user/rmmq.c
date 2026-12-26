#include "mqueue_catalog_app.h"
int main(void){
    if(!mq_ring3())return 2;
    kos_mq_request_t r={0};r.size=sizeof(r);
    if(kos_argc()!=2||!kos_mq_build_name(&r,kos_argv(1))){kos_puts("Usage: rmmq NAME\n");return 1;}
    int32_t rc=kos_user_media_call(KOS_SC_MQ_CATALOG,KOS_MQ_REMOVE,(uint32_t)(uintptr_t)&r,sizeof(r));
    if(rc<0)return mq_error("rmmq",rc);
    kos_printf("Removed queue: %s\n",r.name);return 0;
}
