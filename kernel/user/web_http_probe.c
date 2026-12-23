/* Explicit Ring 3 HTTP fixture; normal browser and disk are unchanged. */
#include "web_http.h"
#define LIBC__STDINT_H
#include <kos/user_tcp.h>
#include "web_runtime.h"
#include <lib/libc/string.h>
#define PEER 0x0a000264u
static web_http_client client;
static unsigned char body[65536];
typedef struct { uint32_t handle; unsigned pending,requested;uint64_t cancel_at; } peer;
static int32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
static void say(const char*s){(void)call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)(uintptr_t)s,strlen(s));}
static void pause_one(void){(void)call(KOS_SC_SLEEP_TICKS,1,0,0);}
static int mono(void*p,uint64_t*out){(void)p;return kos_web_now_us(out);}
static int cancelled(void*ctx){peer*p=ctx;uint64_t now;if(!p->cancel_at)return 0;return !kos_web_now_us(&now)&&now>=p->cancel_at;}
static int pending(peer*p,unsigned kind,kos_user_tcp_result_t*r){
    if(p->pending!=kind)return -20;
    int32_t e=kos_tcp_poll(p->handle,r);
    if(e==KOS_SC_E_AGAIN)return WEB_HTTP_IO_WAIT;
    p->pending=0;
    return e?-20:0;
}
static int tx(void*ctx,const unsigned char*b,size_t n){
    peer*p=ctx;
    if(!p->pending){
        int32_t e=kos_tcp_write(p->handle,b,(unsigned)n);
        if(e==KOS_SC_E_AGAIN)return WEB_HTTP_IO_WAIT;
        if(e)return -20;
        p->pending=1;p->requested=(unsigned)n;
    }
    kos_user_tcp_result_t r;int e=pending(p,1,&r);if(e)return e;
    if(r.result==KOS_SC_E_AGAIN)return WEB_HTTP_IO_WAIT;
    return r.result>0&&!r.count&&(unsigned)r.result<=p->requested?r.result:-20;
}
static int rx(void*ctx,unsigned char*b,size_t n){
    peer*p=ctx;
    if(!p->pending){
        int32_t e=kos_tcp_read(p->handle,100,(unsigned)n);
        if(e==KOS_SC_E_AGAIN)return WEB_HTTP_IO_WAIT;
        if(e)return -20;
        p->pending=2;p->requested=(unsigned)n;
    }
    kos_user_tcp_result_t r;int e=pending(p,2,&r);if(e)return e;
    if(r.result==KOS_SC_E_AGAIN||r.result==KOS_SC_E_TIMEOUT)return WEB_HTTP_IO_WAIT;
    if(r.result<0||r.count!=(uint32_t)r.result||r.count>p->requested||r.count>n)return -20;
    memcpy(b,r.bytes,r.count);return r.result;
}
static int poll(uint32_t h,kos_user_tcp_result_t*r){
    uint64_t start=0,now=0;
    if(kos_web_now_us(&start))return -1;
    for(unsigned n=0;n<1000;n++){
        int32_t e=kos_tcp_poll(h,r);if(e!=KOS_SC_E_AGAIN)return e;
        if(kos_web_now_us(&now)||now<start||now-start>6000000)return -1;
        pause_one();
    }
    return -1;
}
int main(int argc,char**argv){
    if(argc!=2)return 2;
    const char*mode=argv[1];
    int32_t h=kos_tcp_connect_ipv4(PEER,80,5000);
    if(h<=0)return 3;
    kos_user_tcp_result_t r;
    if(poll((uint32_t)h,&r)||r.result||r.count){kos_tcp_cancel(h);return 4;}
    peer p={(uint32_t)h,0,0,0};web_http_io io={&p,tx,rx,mono,cancelled};
    const char*url="http://10.0.2.100/page?x=1#fragment";
    enum web_http_method method=!strcmp(mode,"head")?WEB_HTTP_HEAD:WEB_HTTP_GET;
    uint64_t timeout=!strcmp(mode,"timeout")?500000:20000000;
    int e=web_http_begin(&client,&io,method,url,strlen(url),body,sizeof(body),timeout);
    if(!strcmp(mode,"cancel")){
        uint64_t now;
        if(kos_web_now_us(&now)){kos_tcp_cancel(h);return 5;}
        p.cancel_at=now+800000;
    }
    while(e==WEB_HTTP_MORE){e=web_http_step(&client);if(e==WEB_HTTP_MORE)pause_one();}
    /* Always abandon the private transport; HTTP never reuses a connection. */
    kos_tcp_cancel(h);
    int expected=WEB_HTTP_DONE;
    if(!strcmp(mode,"malformed"))expected=WEB_HTTP_INVALID;
    if(!strcmp(mode,"timeout"))expected=WEB_HTTP_TIMEOUT;
    if(!strcmp(mode,"cancel"))expected=WEB_HTTP_CANCELLED;
    if(e!=expected)return 6;
    if(e==WEB_HTTP_DONE){
        size_t n=method==WEB_HTTP_HEAD?0:4;
        if(client.response.status!=200||client.response.body_len!=n||
           (n&&memcmp(body,"pong",n))||strcmp(client.response.mime,"text/plain")||
           strcmp(client.response.charset,"utf-8"))return 7;
    }else if(client.response.body_len)return 8;
    if(!strcmp(mode,"gui"))say("GUI wait PASS\n");
    else say("HTTP PASS\n");
    return 0;
}
