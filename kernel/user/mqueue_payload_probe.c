#include <kos/user_mqueue.h>
#include <lib/libc/string.h>
static int32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t c){
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
#define PTR(x) ((uint32_t)(uintptr_t)(x))
#define SAY(s) call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,PTR(s),sizeof(s)-1)
#define REQ(test,code) do{if(!(test))return code;}while(0)
static const char receiver_path[]="/home/users/0/mq-receiver.bin";
static const char sender_path[]="/home/users/0/mq-sender.bin";
static const uint8_t bytes[]={0,27,255,65};
static uint32_t my_pid(void){
    kos_user_process_info_t p={0};
    return call(KOS_SC_PROCESS_INFO,PTR(&p),sizeof(p),0)==0?p.pid:0;
}
static void pause(void){(void)call(KOS_SC_SLEEP_TICKS,1,0,0);}
static int32_t file_open(const char* path,uint32_t mode){
    for(unsigned i=0;i<100;++i){
        int32_t h=call(KOS_SC_FILE_OPEN,PTR(path),mode,0);
        if(h!=KOS_SC_E_AGAIN)return h;
        pause();
    }return KOS_SC_E_TIMEOUT;
}
static int write_pid(const char* path,uint32_t pid){
    int32_t h=file_open(path,KOS_SC_OPEN_APPEND);
    if(h<=0)return 0;
    int32_t n=call(KOS_SC_FILE_WRITE,(uint32_t)h,PTR(&pid),sizeof(pid));
    return call(KOS_SC_FILE_CLOSE,(uint32_t)h,0,0)==0&&n==sizeof(pid);
}
static uint32_t read_pid(const char* path){
    uint32_t p=0;int32_t h=file_open(path,KOS_SC_OPEN_READ);
    if(h<=0)return 0;
    int32_t n=call(KOS_SC_FILE_READ,(uint32_t)h,PTR(&p),sizeof(p));
    if(call(KOS_SC_FILE_CLOSE,(uint32_t)h,0,0)!=0||n!=sizeof(p))return 0;
    return p;
}
static void send_request(kos_mq_send_t* r,const char* name,uint32_t pid){
    memset(r,0,sizeof(*r));r->size=sizeof(*r);r->receiver_pid=pid;r->bytes=sizeof(bytes);
    memcpy(r->name,name,strlen(name));memcpy(r->payload,bytes,sizeof(bytes));
}
static void receive_request(kos_mq_receive_t* r,const char* name,uint32_t cap){
    memset(r,0,sizeof(*r));r->size=sizeof(*r);r->capacity=cap;memcpy(r->name,name,strlen(name));
}
static int32_t send(kos_mq_send_t* s){return call(KOS_SC_MQ_SEND,PTR(s),sizeof(*s),0);}
static int32_t recv(kos_mq_receive_t* r){return call(KOS_SC_MQ_RECEIVE,PTR(r),sizeof(*r),0);}
static int exact(const kos_mq_receive_t* r,uint32_t sender){
    if(r->bytes!=sizeof(bytes)||r->sender_pid!=sender||memcmp(r->payload,bytes,sizeof(bytes)))return 0;
    for(uint32_t i=sizeof(bytes);i<sizeof(r->payload);++i)if(r->payload[i])return 0;
    return 1;
}
static int abi(void){
    kos_mq_send_t s;kos_mq_receive_t r;
    send_request(&s,"q2",0);receive_request(&r,"q2",1);
    REQ(call(KOS_SC_MQ_SEND,0,sizeof(s),0)==KOS_SC_E_ADDRESS,10);
    REQ(call(KOS_SC_MQ_SEND,PTR(&s),sizeof(s)-1,0)==KOS_SC_E_ARGUMENT,11);
    REQ(call(KOS_SC_MQ_RECEIVE,0,sizeof(r),0)==KOS_SC_E_ADDRESS,12);
    REQ(call(KOS_SC_MQ_RECEIVE,PTR(&r),sizeof(r),1)==KOS_SC_E_ARGUMENT,13);
    s.receiver_pid=42;REQ(send(&s)==KOS_SC_E_ARGUMENT,14);
    s.receiver_pid=0xfffffffeu;REQ(send(&s)==KOS_SC_E_ACCESS,15);
    s.receiver_pid=0;s.bytes=1025;REQ(send(&s)==KOS_SC_E_ARGUMENT,16);
    send_request(&s,"absent",0);REQ(send(&s)==KOS_SC_E_NOT_FOUND,17);
    send_request(&s,"q2",0);REQ(send(&s)==0,18);
    REQ(recv(&r)==KOS_SC_E_TOO_LONG,19);
    receive_request(&r,"q2",1024);r.sender_pid=42;REQ(recv(&r)==KOS_SC_E_ARGUMENT,20);
    receive_request(&r,"q2",1024);REQ(recv(&r)==0&&exact(&r,my_pid()),21);
    receive_request(&r,"q2",1024);REQ(recv(&r)==KOS_SC_E_AGAIN,22);
    for(unsigned i=0;i<1000;++i){
        REQ(send(&s)==0,23);receive_request(&r,"q2",1024);
        REQ(recv(&r)==0&&exact(&r,my_pid()),24);
    }
    SAY("MQ PAYLOAD ABI PASS\n");return 0;
}
static int wait_peer(void){
    const uint32_t self=my_pid();REQ(self&&write_pid(receiver_path,self),30);
    SAY("MQ RECEIVER READY\n");
    // Let the sender prove a message targeted at us is invisible to it.
    int allowed=0;
    for(unsigned i=0;i<6000;++i){
        int32_t ch=call(KOS_SC_CONSOLE_READ,KOS_SC_STDIN,0,0);
        if(ch=='g'){allowed=1;break;}
        pause();
    }
    REQ(allowed,31);
    uint32_t sender=read_pid(sender_path);REQ(sender&&sender!=self,32);
    kos_mq_receive_t r;
    for(int i=0;i<2;++i){
        receive_request(&r,"q",32);REQ(recv(&r)==0&&exact(&r,sender),33+i);
    }
    receive_request(&r,"q",32);REQ(recv(&r)==KOS_SC_E_AGAIN,35);
    // qdrop deliberately holds a message addressed to this process when it
    // exits; reaping must reclaim that slot before the shell returns.
    SAY("MQ TARGETED EXACT PASS\n");return 0;
}
static int send_peer(void){
    uint32_t target=read_pid(receiver_path),self=my_pid();
    REQ(target&&self&&target!=self&&write_pid(sender_path,self),40);
    kos_mq_send_t s;kos_mq_receive_t r;
    send_request(&s,"q",target);REQ(send(&s)==0&&send(&s)==0,41);
    REQ(send(&s)==KOS_SC_E_AGAIN,42);
    receive_request(&r,"q",32);REQ(recv(&r)==KOS_SC_E_AGAIN,43);
    send_request(&s,"qdrop",target);REQ(send(&s)==0,44);
    SAY("MQ PEER CANNOT READ PASS\n");return 0;
}
static int stale_target(void){
    uint32_t target=read_pid(receiver_path);REQ(target,50);
    kos_mq_send_t s;send_request(&s,"qdrop",target);REQ(send(&s)==KOS_SC_E_ACCESS,51);
    send_request(&s,"qdrop",0);REQ(send(&s)==0,52);
    kos_mq_receive_t r;receive_request(&r,"qdrop",32);REQ(recv(&r)==0&&exact(&r,my_pid()),53);
    SAY("MQ REAP RELEASE PASS\n");return 0;
}
int main(int argc,char** argv){
    if(argc!=2)return 1;
    if(!strcmp(argv[1],"abi"))return abi();
    if(!strcmp(argv[1],"wait"))return wait_peer();
    if(!strcmp(argv[1],"send"))return send_peer();
    if(!strcmp(argv[1],"stale"))return stale_target();
    return 2;
}
