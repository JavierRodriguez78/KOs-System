/* Explicit, isolated TLS test executable. No CA or peer is built into
 * the normal image. This probe takes its test DER CA from the user's disk. */
#include "web_tls.h"
#include <mbedtls/memory_buffer_alloc.h>
#include <mbedtls/platform.h>
#include <psa/crypto.h>
#include <psa/crypto_extra.h>
#include <string.h>
/* The upstream freestanding compiler headers already define these types.
 * Avoid the KOs minimal int8_t/size_t typedefs in this one translation unit. */
#define LIBC__STDINT_H
#include <kos/user_tcp.h>
#include "web_runtime.h"
#include "web_utc.h"

#define PEER 0x0a000264u
#define CAP (256u * 1024u)
static unsigned char heap[512*1024] __attribute__((aligned(16)));
static unsigned char ca[CAP];
static kos_tls_client client;
/* Approved public candidate snapshot; only for the parse-and-refuse lab.
 * This remains deliberately disconnected from browser trust decisions. */
static const unsigned char public_digest[32] = {
    0x70,0xb8,0xcb,0x7a,0x8e,0x4e,0x6d,0x8f,0x6f,0x5b,0xb9,0xf2,0xc0,0x68,0x1a,0xad,
    0x15,0x80,0xe3,0x3d,0xc2,0xf5,0xef,0x0b,0xdf,0xda,0x53,0x4c,0x07,0x6a,0xd1,0x9c
};
typedef struct { uint32_t handle; unsigned pending, requested, cancel; } peer;

static int32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
static void say(const char *s) {
    (void)call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)(uintptr_t)s,strlen(s));
}
static void pause_one(void) { (void)call(KOS_SC_SLEEP_TICKS,1,0,0); }
static void platform_exit(int code) {
    (void)call(KOS_SC_EXIT,(uint32_t)code,0,0);
    for (;;) pause_one();
}
static int mono(void *ctx,uint64_t *out) { (void)ctx; return kos_web_now_us(out); }
static int utc(void *ctx,uint64_t *lo,uint64_t *hi) {
    (void)ctx; kos_web_utc_window w;
    if(kos_web_utc_for_certificates(&w)!=KOS_UTC_TRUSTED)return -1;
    *lo=w.earliest;*hi=w.latest;return 0;
}
static int cancelled(void *ctx) { return ((peer*)ctx)->cancel!=0; }
static int pending_result(peer *p,unsigned kind,unsigned length,kos_user_tcp_result_t *r) {
    if(p->pending!=kind||length<p->requested)return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    int32_t e=kos_tcp_poll(p->handle,r);
    if(e==KOS_SC_E_AGAIN)return kind==1?MBEDTLS_ERR_SSL_WANT_WRITE:MBEDTLS_ERR_SSL_WANT_READ;
    if(e!=0)return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    p->pending=0;
    return 0;
}
static int tx(void *ctx,const unsigned char *buf,size_t len) {
    peer *p=ctx; unsigned n=len>KOS_USER_TCP_MAX_BYTES?KOS_USER_TCP_MAX_BYTES:(unsigned)len;
    if(!p->pending) {
        int32_t e=kos_tcp_write(p->handle,buf,n);
        if(e==KOS_SC_E_AGAIN)return MBEDTLS_ERR_SSL_WANT_WRITE;
        if(e)return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        p->pending=1;p->requested=n;
    }
    kos_user_tcp_result_t r;
    int e=pending_result(p,1,n,&r);
    if(e)return e;
    if(r.result==KOS_SC_E_AGAIN)return MBEDTLS_ERR_SSL_WANT_WRITE;
    return r.result>0&&!r.count&&(unsigned)r.result<=p->requested?r.result:MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int rx(void *ctx,unsigned char *buf,size_t len) {
    peer *p=ctx; unsigned n=len>KOS_USER_TCP_MAX_BYTES?KOS_USER_TCP_MAX_BYTES:(unsigned)len;
    if(!p->pending) {
        int32_t e=kos_tcp_read(p->handle,100,n);
        if(e==KOS_SC_E_AGAIN)return MBEDTLS_ERR_SSL_WANT_READ;
        if(e)return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        p->pending=2;p->requested=n;
    }
    kos_user_tcp_result_t r;
    int e=pending_result(p,2,n,&r);
    if(e)return e;
    if(r.result==KOS_SC_E_AGAIN||r.result==KOS_SC_E_TIMEOUT)return MBEDTLS_ERR_SSL_WANT_READ;
    if(r.result<0||r.count!=(uint32_t)r.result||r.count>p->requested)
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    memcpy(buf,r.bytes,r.count);
    return r.result;
}
static int poll(uint32_t h,kos_user_tcp_result_t *r) {
    uint64_t start=0,now=0;
    if(kos_web_now_us(&start))return -1;
    for(unsigned n=0;n<1000;n++) {
        int32_t e=kos_tcp_poll(h,r);
        if(e!=KOS_SC_E_AGAIN)return e;
        if(kos_web_now_us(&now)||now<start||now-start>6000000)return -1;
        pause_one();
    }
    return -1;
}
static int read_ca(void) {
    const char *path="/home/users/0/tls.der";
    int32_t fd=call(KOS_SC_FILE_OPEN,(uint32_t)(uintptr_t)path,KOS_SC_OPEN_READ,0);
    if(fd<0)return -1;
    unsigned used=0;int ok=0;
    while(used<sizeof(ca)) {
        unsigned n=sizeof(ca)-used;
        if(n>KOS_SC_IO_BYTES)n=KOS_SC_IO_BYTES;
        int32_t r=call(KOS_SC_FILE_READ,fd,(uint32_t)(uintptr_t)(ca+used),n);
        if(r==0){ok=1;break;}
        if(r<0||(unsigned)r>n)break;
        used+=(unsigned)r;
    }
    if(call(KOS_SC_FILE_CLOSE,fd,0,0))ok=0;
    return ok&&used?(int)used:-1;
}
static int waiting(int e){ return e==MBEDTLS_ERR_SSL_WANT_READ||e==MBEDTLS_ERR_SSL_WANT_WRITE; }
static void errcode(int e) {
    static const char digits[]="0123456789abcdef";
    char s[]="TLS ERROR 00000000\n";
    unsigned v=(unsigned)e;
    for(unsigned i=0;i<8;i++){s[10+7-i]=digits[v&15];v>>=4;}
    say(s);
}
int main(int argc,char **argv) {
    if(argc!=2)return 2;
    const char *mode=argv[1];
    if(!strcmp(mode,"no-clock")) {
        uint64_t lo,hi;
        if(!utc(NULL,&lo,&hi))return 3;
        say("TLS NO CLOCK PASS\n");return 0;
    }
    mbedtls_platform_set_exit(platform_exit);
    mbedtls_memory_buffer_alloc_init(heap,sizeof(heap));
    psa_status_t ps=psa_crypto_init();
    if(!strcmp(mode,"no-seed")) {
        if(ps==PSA_SUCCESS)return 4;
        say("TLS NO SEED PASS\n");return 0;
    }
    if(ps!=PSA_SUCCESS){say("TLS SEED FAILURE\n");return 5;}
    int ca_len=read_ca();
    if(ca_len<0)return 6;
    uint64_t lo,hi;
    if(utc(NULL,&lo,&hi)){say("TLS CLOCK FAILURE\n");return 7;}
    if(!strcmp(mode,"bundle")||!strcmp(mode,"bundle-bad")) {
        peer p={0,0,0,0}; kos_tls_io io={&p,tx,rx,mono,utc,cancelled};
        int e=kos_tls_begin_bundle(&client,&io,"tls.test",ca,(size_t)ca_len,public_digest,25000000);
        kos_tls_free(&client);mbedtls_psa_crypto_free();mbedtls_memory_buffer_alloc_free();
        if((!strcmp(mode,"bundle") && !e)||(!strcmp(mode,"bundle-bad") && e==MBEDTLS_ERR_X509_CERT_VERIFY_FAILED)) {
            say("TLS BUNDLE PASS\n");return 0;
        }
        errcode(e);return 15;
    }
    int32_t h=kos_tcp_connect_ipv4(PEER,443,5000);
    if(h<=0){say("TLS CONNECT FAILURE\n");return 8;}
    kos_user_tcp_result_t r;
    if(poll((uint32_t)h,&r)||r.result||r.count){kos_tcp_cancel(h);return 9;}
    peer p={(uint32_t)h,0,0,0};
    kos_tls_io io={&p,tx,rx,mono,utc,cancelled};
    const char *name=!strcmp(mode,"wrong-name")?"wrong.test":!strcmp(mode,"ip")?"10.0.2.100":!strcmp(mode,"bad-ip")?"10.0.2.101":"tls.test";
    int e=kos_tls_begin(&client,&io,name,
                         ca,(size_t)ca_len,!strcmp(mode,"timeout")?2000000:25000000);
    if(!strcmp(mode,"cancel"))p.cancel=1;
    if(!e){ do{e=kos_tls_step(&client);if(waiting(e))pause_one();}while(waiting(e)); }
    if(e) {
        errcode(e);kos_tls_free(&client);kos_tcp_cancel(h);
        mbedtls_psa_crypto_free();mbedtls_memory_buffer_alloc_free();
        if(((!strcmp(mode,"wrong-name")||!strcmp(mode,"wrong-ca")||!strcmp(mode,"cn-only")||!strcmp(mode,"bad-ip")||!strcmp(mode,"incomplete")) && e==MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) ||
           (!strcmp(mode,"cancel") && e==MBEDTLS_ERR_SSL_INTERNAL_ERROR) ||
           (!strcmp(mode,"timeout") && e==MBEDTLS_ERR_SSL_TIMEOUT)) {
            say("TLS DENIED PASS\n");return 0;
        }
        return 10;
    }
    if(strcmp(mode,"good")&&strcmp(mode,"ip")&&strcmp(mode,"chain")){kos_tls_free(&client);kos_tcp_cancel(h);return 11;}
    unsigned sent=0,got=0; unsigned char reply[4];
    while(sent<4){
        e=kos_tls_write(&client,(const unsigned char*)"ping"+sent,4-sent);
        if(waiting(e)){pause_one();continue;}
        if(e<=0)break;
        sent+=(unsigned)e;
    }
    if(sent==4)while(got<4){
        e=kos_tls_read(&client,reply+got,4-got);
        if(waiting(e)){pause_one();continue;}
        if(e<=0)break;
        got+=(unsigned)e;
    }
    if(got!=4||memcmp(reply,"pong",4)){errcode(e);kos_tls_free(&client);kos_tcp_cancel(h);return 12;}
    do{e=kos_tls_notify_close(&client);if(waiting(e))pause_one();}while(waiting(e));
    kos_tls_free(&client);
    if(e){errcode(e);kos_tcp_cancel(h);return 13;}
    if(kos_tcp_close(h)||poll(h,&r)||r.result||r.count){kos_tcp_cancel(h);return 14;}
    mbedtls_psa_crypto_free();
    mbedtls_memory_buffer_alloc_free();
    say("TLS13 VERIFIED ECHO PASS\n");
    return 0;
}
