#include "mqueue_catalog_app.h"
static int stop_asked(void){
    for(int i=0;i<32;++i){
        int32_t ch=kos_user_media_call(KOS_SC_CONSOLE_READ,KOS_SC_STDIN,0,0);
        if(ch<0)break;
        if(ch==27||ch=='q'||ch=='Q')return 1;
    }
    return 0;
}
int main(void){
    if(!mq_ring3())return 2;
    kos_mq_receive_t r={0};r.size=sizeof(r);r.capacity=KOS_MQ_MAX_MESSAGE_BYTES;
    kos_mq_request_t name={0};
    int argc=kos_argc(),arg=2;uint32_t wait=0;
    if(argc<2||!kos_mq_build_name(&name,kos_argv(1)))goto usage;
    memcpy(r.name,name.name,sizeof(r.name));
    if(arg<argc&&strcmp(kos_argv(arg),"--wait")!=0){
        if(!kos_mq_parse(kos_argv(arg++),KOS_MQ_MAX_MESSAGE_BYTES,&r.capacity))goto usage;
    }
    if(arg<argc){
        if(strcmp(kos_argv(arg++),"--wait")!=0||arg>=argc||
            !kos_mq_parse(kos_argv(arg++),KOS_MQ_WAIT_MAX_MS,&wait))goto usage;
    }
    if(arg!=argc)goto usage;
    const uint32_t start=kos_uptime_ms();
    if(wait)kos_printf("Waiting for message; Esc or q stops\n");
    for(;;){
        if(wait&&stop_asked()){kos_puts("mqrecv: cancelled\n");return 2;}
        int32_t rc=kos_user_media_call(KOS_SC_MQ_RECEIVE,(uint32_t)(uintptr_t)&r,sizeof(r),0);
        if(rc==KOS_SC_OK)break;
        if(rc!=KOS_SC_E_AGAIN)return mq_error("mqrecv",rc);
        if(!wait){kos_puts("mqrecv: no matching message\n");return 1;}
        if(kos_uptime_ms()-start>=wait){kos_puts("mqrecv: timed out\n");return 2;}
        // A sleeping receiver must not poll at full CPU speed.
        if(kos_user_media_call(KOS_SC_SLEEP_TICKS,1,0,0)<0)
            (void)kos_user_media_call(KOS_SC_YIELD,0,0,0);
    }
    if(!r.sender_pid||!r.bytes||r.bytes>r.capacity)return 1;
    kos_printf("Received %u bytes from PID %u (Ring 3)\n",r.bytes,r.sender_pid);
    // Escape arbitrary binary data, including control sequences, before
    // displaying it. The syscall returns the exact unescaped bytes.
    static const char hex[]="0123456789abcdef";
    for(uint32_t i=0;i<r.bytes;++i){
        uint8_t c=r.payload[i];char out[5]={0};
        if(c>=32&&c<=126&&c!='\\')out[0]=(char)c;
        else {out[0]='\\';out[1]='x';out[2]=hex[c>>4];out[3]=hex[c&15];}
        kos_puts(out);
    }
    kos_puts("\n");return 0;
usage:
    kos_puts("Usage: mqrecv NAME [1..1024 bytes] [--wait 1..30000 ms]\n");return 1;
}
