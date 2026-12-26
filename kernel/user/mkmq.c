#include "mqueue_catalog_app.h"
int main(void){
    if(!mq_ring3())return 2;
    kos_mq_request_t r={0};r.size=sizeof(r);r.max_messages=KOS_MQ_DEFAULT_MESSAGES;r.max_message_bytes=KOS_MQ_DEFAULT_MESSAGE_BYTES;
    int argc=kos_argc();
    if(argc<2||argc>4||!kos_mq_build_name(&r,kos_argv(1))||
       (argc>=3&&!kos_mq_parse(kos_argv(2),KOS_MQ_MAX_MESSAGES,&r.max_messages))||
       (argc==4&&!kos_mq_parse(kos_argv(3),KOS_MQ_MAX_MESSAGE_BYTES,&r.max_message_bytes))||
       !kos_mq_limits_valid(r.max_messages,r.max_message_bytes)){
        kos_puts("Usage: mkmq NAME [1..64 messages] [1..1024 bytes] (max 16384 bytes total)\n");return 1;}
    int32_t rc=kos_user_media_call(KOS_SC_MQ_CATALOG,KOS_MQ_CREATE,(uint32_t)(uintptr_t)&r,sizeof(r));
    if(rc<0)return mq_error("mkmq",rc);
    kos_printf("Created queue: %s (%u x %u bytes)\n",r.name,r.max_messages,r.max_message_bytes);return 0;
}
