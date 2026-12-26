#include "mqueue_catalog_app.h"
int main(void){
    if(!mq_ring3())return 2;
    kos_mq_send_t r={0};r.size=sizeof(r);
    kos_mq_request_t name={0};
    int argc=kos_argc();
    if(argc<4||!kos_mq_build_name(&name,kos_argv(1))||!kos_mq_parse_pid(kos_argv(2),&r.receiver_pid)){
        kos_puts("Usage: mqsend NAME PID|0 MESSAGE\n");return 1;
    }
    memcpy(r.name,name.name,sizeof(r.name));
    for(int i=3;i<argc;++i){
        const char* text=kos_argv(i);
        if(i>3){if(r.bytes==sizeof(r.payload))return mq_error("mqsend",KOS_SC_E_TOO_LONG);r.payload[r.bytes++]=' ';}
        for(;*text;++text){
            if(r.bytes==sizeof(r.payload))return mq_error("mqsend",KOS_SC_E_TOO_LONG);
            r.payload[r.bytes++]=(uint8_t)*text;
        }
    }
    if(!r.bytes)return mq_error("mqsend",KOS_SC_E_ARGUMENT);
    int32_t rc=kos_user_media_call(KOS_SC_MQ_SEND,(uint32_t)(uintptr_t)&r,sizeof(r),0);
    if(rc<0)return mq_error("mqsend",rc);
    kos_printf("Sent %u bytes (Ring 3)\n",r.bytes);return 0;
}
