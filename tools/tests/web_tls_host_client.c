#define _POSIX_C_SOURCE 200809L
#include "web_tls.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <psa/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

struct peer { int fd; const char *mode; };
static int send_cb(void *context,const unsigned char *b,size_t n) {
    struct peer *p=context;
    if(n>31)n=31; /* exercise partial transport writes */
    ssize_t r=send(p->fd,b,n,MSG_NOSIGNAL);
    if(r>=0)return (int)r;
    return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR ?
        MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int recv_cb(void *context,unsigned char *b,size_t n) {
    struct peer *p=context;
    if(n>47)n=47;
    ssize_t r=recv(p->fd,b,n,0);
    if(r>=0)return (int)r;
    return errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR ?
        MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}
static int mono(void *context,uint64_t *out) {
    (void)context; struct timespec tm;
    if(clock_gettime(CLOCK_MONOTONIC,&tm))return -1;
    *out=(uint64_t)tm.tv_sec*1000000+tm.tv_nsec/1000;
    return 0;
}
static int utc(void *context,uint64_t *lo,uint64_t *hi) {
    struct peer *p=context;
    if(!strcmp(p->mode,"no-clock"))return -1;
    time_t now=time(NULL);
    if(now<2)return -1;
    *lo=(uint64_t)now-1; *hi=(uint64_t)now+1;
    if(!strcmp(p->mode,"overlap")) *hi+=86400*5;
    return 0;
}
static int cancelled(void *context) {
    return !strcmp(((struct peer*)context)->mode,"cancel");
}
static int waiting(int e) {
    return e==MBEDTLS_ERR_SSL_WANT_READ||e==MBEDTLS_ERR_SSL_WANT_WRITE;
}
static void pause_short(void) { struct timespec t={0,1000000}; nanosleep(&t,NULL); }
int main(int argc,char **argv) {
    if(argc!=5&&argc!=6)return 2;
    struct peer p={-1,argv[4]};
    static unsigned char ca[256*1024+1];
    unsigned char reply[4], approved[32];
    FILE *f=fopen(argv[1],"rb");
    if(!f)return 2;
    size_t len=fread(ca,1,sizeof(ca),f);
    if(ferror(f)||!feof(f)){fclose(f);return 2;} fclose(f);
    if(psa_crypto_init()!=PSA_SUCCESS)return 2;
    kos_tls_io io={&p,send_cb,recv_cb,mono,utc,cancelled};
    kos_tls_client c;
    if(strcmp(p.mode,"bundle-only")) {
        p.fd=socket(AF_INET,SOCK_STREAM,0);
        struct sockaddr_in addr={0};
        addr.sin_family=AF_INET; addr.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        addr.sin_port=htons((unsigned short)atoi(argv[2]));
        if(p.fd<0||connect(p.fd,(struct sockaddr*)&addr,sizeof(addr))||
           fcntl(p.fd,F_SETFL,O_NONBLOCK)<0)return 2;
    }
    uint64_t timeout=!strcmp(p.mode,"timeout") ? 400000 : 5000000;
    int e;
    if(argc==6) {
        if(strlen(argv[5])!=64)return 2;
        for(unsigned n=0;n<32;n++) {
            unsigned byte=0;
            if(sscanf(argv[5]+2*n,"%2x",&byte)!=1)return 2;
            approved[n]=(unsigned char)byte;
        }
        e=kos_tls_begin_bundle(&c,&io,argv[3],ca,len,approved,timeout);
    } else e=kos_tls_begin(&c,&io,argv[3],ca,len,timeout);
    if(!strcmp(p.mode,"bundle-only")) {
        printf("BUNDLE LOAD RESULT %d\n",e);kos_tls_free(&c);return e?1:0;
    }
    if(!e) { do {e=kos_tls_step(&c); if(waiting(e))pause_short();}while(waiting(e)); }
    if(!e) {
        size_t used=0;
        while(used<4) {
            e=kos_tls_write(&c,(const unsigned char*)"ping"+used,4-used);
            if(waiting(e)){pause_short();continue;}
            if(e<=0)break;
            used+=(size_t)e;
        }
        if(used==4) {
            used=0;
            while(used<4) {
                e=kos_tls_read(&c,reply+used,4-used);
                if(waiting(e)){pause_short();continue;}
                if(e<=0)break;
                used+=(size_t)e;
            }
            if(used==4&&!memcmp(reply,"pong",4)) {
                do {e=kos_tls_notify_close(&c);if(waiting(e))pause_short();}while(waiting(e));
                if(!e)puts("TLS13 VERIFIED ECHO PASS");
            } else if(e>=0)e=MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        } else if(e>=0)e=MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    printf("TLS RESULT %d\n",e);
    kos_tls_free(&c); close(p.fd);
    return e?1:0;
}
