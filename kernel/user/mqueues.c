#include "mqueue_catalog_app.h"
int main(void){
    if(!mq_ring3())return 2;
    if(kos_argc()!=1){kos_puts("Usage: mqueues\n");return 1;}
    kos_mq_snapshot_t s={0};
    int32_t r=kos_user_media_call(KOS_SC_MQ_CATALOG,KOS_MQ_LIST,(uint32_t)(uintptr_t)&s,sizeof(s));
    if(r<0)return mq_error("mqueues",r);
    if(s.size!=sizeof(s)||s.count>KOS_MQ_LIMIT||s.reserved_bytes>s.max_bytes||s.max_bytes!=KOS_MQ_MAX_SESSION_BYTES)return 1;
    kos_printf("Own session queues (Ring 3): %u/%u\n",s.count,KOS_MQ_LIMIT);
    kos_printf("Reserved: %u/%u bytes\n",s.reserved_bytes,s.max_bytes);
    for(uint32_t i=0;i<s.count;++i){
        const kos_mq_entry_t* e=&s.entries[i];
        if(!kos_mq_name_valid(e->name)||!kos_mq_limits_valid(e->max_messages,e->max_message_bytes)||e->message_count>e->max_messages)return 1;
        kos_printf("%s: %u/%u msgs x %u bytes\n",e->name,e->message_count,e->max_messages,e->max_message_bytes);
    }
    return 0;
}
