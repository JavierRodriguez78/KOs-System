#include "web_http.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef struct {
    const char *input;size_t len,pos,fragment;
    unsigned calls,blocked,cancel,abort;
    uint64_t time;
    char sent[1600];size_t used;
} fixture;
static int tx(void *p,const unsigned char *b,size_t n) {
    fixture*f=p;assert(n<=512);if(++f->calls%3==0)return WEB_HTTP_IO_WAIT;
    if(n>7)n=7;
    assert(f->used+n<sizeof(f->sent));
    memcpy(f->sent+f->used,b,n);f->used+=n;return (int)n;
}
static int rx(void *p,unsigned char*b,size_t n) {
    fixture*f=p;assert(n<=512);if(f->blocked||++f->calls%3==0)return WEB_HTTP_IO_WAIT;
    if(f->pos==f->len)return f->abort?-20:0;
    if(n>f->len-f->pos)n=f->len-f->pos;
    if(n>f->fragment)n=f->fragment;
    memcpy(b,f->input+f->pos,n);f->pos+=n;return(int)n;
}
static int now(void*p,uint64_t*out){fixture*f=p;*out=++f->time;return 0;}
static int cancel(void*p){return ((fixture*)p)->cancel;}
static unsigned count=0;
static web_http_client client;
static unsigned char body[66];
static int start(fixture*f,int method,const char*url,size_t cap){
    web_http_io io={f,tx,rx,now,cancel};
    memset(body,0xa5,sizeof(body));
    return web_http_begin(&client,&io,method,url,strlen(url),body+1,cap,10000000);
}
static int finish(void){
    int e=WEB_HTTP_MORE;
    for(unsigned n=0;e==WEB_HTTP_MORE&&n<100000;n++)e=web_http_step(&client);
    assert(e!=WEB_HTTP_MORE);
    assert(body[0]==0xa5&&body[65]==0xa5);
    assert(web_http_step(&client)==e);
    assert(e==0||client.response.body_len==0);
    return e;
}
static void check(const char *name,const char*response,int method,int expected,const char*payload){
    for(size_t fragment=1;fragment<=31;fragment=fragment==1?7:fragment==7?31:32){
        fixture f={.input=response,.len=strlen(response),.fragment=fragment};
        assert(start(&f,method,"http://example.test:8080/a?x=1#ignore",64)==WEB_HTTP_MORE);
        int e=finish();
        if(e!=expected){fprintf(stderr,"%s fragment %zu: %d != %d\n",name,fragment,e,expected);assert(0);}
        if(!e){assert(client.response.body_len==strlen(payload));assert(!memcmp(body+1,payload,strlen(payload)));}
        f.sent[f.used]=0;
        assert(strstr(f.sent,method==WEB_HTTP_HEAD?"HEAD /a?x=1 HTTP/1.1\r\n":"GET /a?x=1 HTTP/1.1\r\n"));
        assert(strstr(f.sent,"Host: example.test:8080\r\n"));assert(!strstr(f.sent,"ignore"));
        assert(strstr(f.sent,"Accept-Encoding: identity\r\n"));
    }
    printf("%s PASS\n",name);++count;
}
int main(void){
    check("fixed","HTTP/1.1 200 OK\r\nContent-Length: 4\r\nContent-Type: Text/HTML; charset=\"UTF-8\"\r\n\r\npong",WEB_HTTP_GET,0,"pong");
    assert(!strcmp(client.response.mime,"text/html")&&!strcmp(client.response.charset,"utf-8"));
    check("chunked","HTTP/1.1 200 OK\r\nTransfer-Encoding: Chunked\r\n\r\n2\r\npo\r\n2\r\nng\r\n0\r\nX-Trace: yes\r\n\r\n",WEB_HTTP_GET,0,"pong");
    check("close","HTTP/1.1 200 OK\r\nConnection: close\r\n\r\npong",WEB_HTTP_GET,0,"pong");
    check("zero","HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n",WEB_HTTP_GET,0,"");
    check("head","HTTP/1.1 200 OK\r\nContent-Length: 987654\r\n\r\n",WEB_HTTP_HEAD,0,"");
    check("204","HTTP/1.1 204 No Content\r\n\r\n",WEB_HTTP_GET,0,"");
    check("304","HTTP/1.1 304 Not Modified\r\nContent-Length: 4\r\n\r\n",WEB_HTTP_GET,0,"");
    check("informational","HTTP/1.1 103 Early Hints\r\nLink: <x>\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\npong",WEB_HTTP_GET,0,"pong");
    check("ambiguous","HTTP/1.1 200 OK\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\npong",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("duplicate-length","HTTP/1.1 200 OK\r\nContent-Length: 4\r\nContent-Length: 4\r\n\r\npong",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("bad-length","HTTP/1.1 200 OK\r\nContent-Length: +4\r\n\r\npong",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("oversize","HTTP/1.1 200 OK\r\nContent-Length: 65\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    check("truncated","HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\npong",WEB_HTTP_GET,WEB_HTTP_TRUNCATED,"");
    check("chunk-truncated","HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\npong\r\n0\r\n",WEB_HTTP_GET,WEB_HTTP_TRUNCATED,"");
    check("bad-chunk","HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nz\r\n",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("chunk-trailer","HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n0\r\nContent-Length: 1\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("chunk-overflow","HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nffffffffffffffffffffffffffff\r\n",WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    check("encoding","HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_UNSUPPORTED,"");
    check("transfer-unsupported","HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip, chunked\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_UNSUPPORTED,"");
    check("folding","HTTP/1.1 200 OK\r\n X: evil\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("bare-lf","HTTP/1.1 200 OK\nContent-Length: 0\n\n",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("header-space","HTTP/1.1 200 OK\r\nContent-Length : 0\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    check("switching","HTTP/1.1 101 Switching Protocols\r\n\r\n",WEB_HTTP_GET,WEB_HTTP_UNSUPPORTED,"");
    check("redirect","HTTP/1.1 302 Found\r\nLocation: /next?q=2\r\nContent-Length: 0\r\n\r\n",WEB_HTTP_GET,0,"");
    struct web_url out,doc=client.url;
    assert(web_http_redirect(&client,&doc,0,0,&out)==0&&!strcmp(out.path,"/next"));
    assert(web_http_redirect(&client,&doc,0,5,&out)==WEB_HTTP_POLICY);++count;
    check("redirect-scheme","HTTP/1.1 302 Found\r\nLocation: file:/secret\r\nContent-Length: 0\r\n\r\n",WEB_HTTP_GET,0,"");
    assert(web_http_redirect(&client,&doc,0,0,&out)==WEB_HTTP_POLICY);++count;
    check("redirect-origin","HTTP/1.1 302 Found\r\nLocation: http://other.test/x\r\nContent-Length: 0\r\n\r\n",WEB_HTTP_GET,0,"");
    assert(web_http_redirect(&client,&doc,1,0,&out)==WEB_HTTP_POLICY);++count;
    fixture f={.blocked=1,.fragment=1};
    assert(start(&f,WEB_HTTP_GET,"http://example.test/",64)==WEB_HTTP_MORE);
    f.cancel=1;assert(finish()==WEB_HTTP_CANCELLED);++count;
    f=(fixture){.blocked=1,.fragment=1};assert(start(&f,WEB_HTTP_GET,"http://example.test/",64)==WEB_HTTP_MORE);
    f.time=client.deadline;assert(finish()==WEB_HTTP_TIMEOUT);++count;
    f=(fixture){.fragment=1};assert(start(&f,WEB_HTTP_GET,"https://example.test/",64)==WEB_HTTP_POLICY&&f.calls==0);++count;
    f=(fixture){.input="HTTP/1.1 200 OK\r\n\r\npong",.fragment=512,.abort=1};f.len=strlen(f.input);
    assert(start(&f,WEB_HTTP_GET,"http://example.test/",64)==WEB_HTTP_MORE);assert(finish()==WEB_HTTP_TRANSPORT);++count;
    f=(fixture){.input="HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\nbad",.fragment=512};f.len=strlen(f.input);
    assert(start(&f,WEB_HTTP_GET,"http://example.test/",64)==WEB_HTTP_MORE);assert(finish()==WEB_HTTP_INVALID);++count;
    static char big[WEB_HTTP_HEADER_MAX+4096];
    /* #174: a long field the client does not read goes by unread... */
    size_t at=(size_t)snprintf(big,sizeof(big),"HTTP/1.1 200 OK\r\nContent-Security-Policy: ");
    memset(big+at,'x',4600);at+=4600;
    snprintf(big+at,sizeof(big)-at,"\r\nContent-Length: 4\r\n\r\npong");
    check("long-unread-field",big,WEB_HTTP_GET,WEB_HTTP_DONE,"pong");
    /* ...but the fields that frame or describe the answer must fit */
    at=(size_t)snprintf(big,sizeof(big),"HTTP/1.1 200 OK\r\nContent-Type: text/html; x=");
    memset(big+at,'x',1300);at+=1300;
    snprintf(big+at,sizeof(big)-at,"\r\nContent-Length: 4\r\n\r\npong");
    check("line-limit",big,WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    /* a name that does not end within the line, and a long trailer */
    memset(big,'x',sizeof(big));memcpy(big,"HTTP/1.1 200 OK\r\nX",18);big[18+1300]=0;
    check("name-limit",big,WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    at=(size_t)snprintf(big,sizeof(big),"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4\r\npong\r\n0\r\nX-Trailer: ");
    memset(big+at,'x',1300);at+=1300;
    snprintf(big+at,sizeof(big)-at,"\r\n\r\n");
    check("trailer-limit",big,WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    /* and all of the header block is still bounded */
    at=(size_t)snprintf(big,sizeof(big),"HTTP/1.1 200 OK\r\n");
    for(unsigned n=0;n<WEB_HTTP_HEADER_MAX/2000+1;n++){
        at+=(size_t)snprintf(big+at,sizeof(big)-at,"X-Long-%u: ",n);
        memset(big+at,'y',2000);at+=2000;memcpy(big+at,"\r\n",2);at+=2;
    }
    snprintf(big+at,sizeof(big)-at,"Content-Length: 4\r\n\r\npong");
    check("header-block-limit",big,WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    size_t off=(size_t)snprintf(big,sizeof(big),"HTTP/1.1 200 OK\r\n");
    for(unsigned n=0;n<65;n++)off+=(size_t)snprintf(big+off,sizeof(big)-off,"X-%u: y\r\n",n);
    memcpy(big+off,"\r\n",3);
    check("field-limit",big,WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    memcpy(big,"HTTP/1.1 200 OK\r\n\r\n",19);
    memset(big+19,'x',65);big[84]=0;
    check("eof-body-limit",big,WEB_HTTP_GET,WEB_HTTP_LIMIT,"");
    check("chunk-extension","HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n4;tag=yes\r\npong\r\n0\r\n\r\n",
          WEB_HTTP_GET,WEB_HTTP_INVALID,"");
    f=(fixture){.blocked=1,.fragment=1,.time=100};
    assert(start(&f,WEB_HTTP_GET,"http://example.test/",64)==WEB_HTTP_MORE);
    f.time=0;assert(finish()==WEB_HTTP_TIMEOUT);++count;
    f=(fixture){.fragment=1};
    assert(start(&f,WEB_HTTP_GET,"http://example.test/%0d%0aevil",64)==WEB_HTTP_POLICY);++count;
    /* Deterministic malformed-byte corpus; no unbounded processing or writes. */
    unsigned seed=17;
    for(unsigned n=0;n<1024;n++){
        unsigned char bytes[128];size_t len=n%sizeof(bytes);
        for(size_t i=0;i<len;i++){seed=seed*1664525u+1013904223u;bytes[i]=(unsigned char)(seed>>24);}
        f=(fixture){.input=(const char*)bytes,.len=len,.fragment=(n%31)+1};
        assert(start(&f,WEB_HTTP_GET,"http://example.test/",64)==WEB_HTTP_MORE);
        assert(finish()<0);
    }
    puts("1024 bounded malformed byte streams PASS");++count;
    printf("HTTP checks=%u PASS\n",count);return 0;
}
