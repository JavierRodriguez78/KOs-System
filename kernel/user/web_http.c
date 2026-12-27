#include "web_http.h"
#ifdef KOS_HTTP_GUEST
#include <lib/libc/string.h>
#else
#include <string.h>
#endif

enum { SEND=1, STATUS, HEADER, FIXED, EOF_BODY, CHUNK_SIZE, CHUNK_BODY,
       CHUNK_CR, CHUNK_LF, TRAILER, FINISHED, FAILED };
static int fail(web_http_client *c,int e) {
    c->state=FAILED;c->result=e;c->response.body_len=0;return e;
}
static int done(web_http_client *c) {
    c->state=FINISHED;c->response.body_len=c->used;c->result=WEB_HTTP_DONE;return WEB_HTTP_DONE;
}
static unsigned char lower(unsigned char x) {
    return x>='A'&&x<='Z'?(unsigned char)(x+('a'-'A')):x;
}
static int eq(const char *a,size_t n,const char *b) {
    size_t m=strlen(b);
    if(n!=m)return 0;
    for(size_t i=0;i<n;++i)if(lower((unsigned char)a[i])!=lower((unsigned char)b[i]))return 0;
    return 1;
}
static int token(unsigned char x) {
    return (x>='a'&&x<='z')||(x>='A'&&x<='Z')||(x>='0'&&x<='9')||x==96||
           (x && memchr("!#$%&'*+-.^_|~",x,sizeof("!#$%&'*+-.^_|~")-1)!=NULL);
}
static int copy_lower(char *out,size_t cap,const char *s,size_t n) {
    if(!n||n>=cap)return WEB_HTTP_LIMIT;
    for(size_t i=0;i<n;i++)out[i]=(char)lower((unsigned char)s[i]);
    out[n]=0;return 0;
}
static int append(web_http_client *c,const char *s) {
    size_t n=strlen(s);
    if(n>sizeof(c->request)-1-c->request_len)return WEB_HTTP_LIMIT;
    memcpy(c->request+c->request_len,s,n);
    c->request_len+=n;c->request[c->request_len]=0;return 0;
}
static int request(web_http_client *c) {
    if(append(c,c->method==WEB_HTTP_HEAD?"HEAD ":"GET ")||append(c,c->url.path))return WEB_HTTP_LIMIT;
    if(c->url.has_query && (append(c,"?")||append(c,c->url.query)))return WEB_HTTP_LIMIT;
    if(append(c," HTTP/1.1\r\nHost: ")||append(c,c->url.host))return WEB_HTTP_LIMIT;
    if(c->url.port!=(c->url.scheme==WEB_URL_HTTPS?443u:80u)) {
        char digits[7];size_t p=sizeof(digits)-1;unsigned v=c->url.port;digits[p]=0;
        do{digits[--p]=(char)('0'+v%10u);v/=10u;}while(v);
        if(append(c,":")||append(c,digits+p))return WEB_HTTP_LIMIT;
    }
    return append(c,"\r\nConnection: close\r\nAccept-Encoding: identity\r\nAccept: */*\r\n"
                    "User-Agent: KOs-Browser/0.1\r\n\r\n");
}
static int begin(web_http_client *c,const web_http_io *io,enum web_http_method method,
                 const char *url,size_t url_len,unsigned char *body,size_t capacity,uint64_t timeout,
                 enum web_url_scheme scheme) {
    uint64_t now;
    if(!c)return WEB_HTTP_INVALID;
    memset(c,0,sizeof(*c));
    if(!io||!io->send||!io->recv||!io->now_us||!io->cancelled||
       (method!=WEB_HTTP_GET&&method!=WEB_HTTP_HEAD)||(!body&&capacity)||
       capacity>WEB_HTTP_BODY_MAX||!timeout||timeout>30000000u)
        return fail(c,WEB_HTTP_INVALID);
    if(web_url_parse(url,url_len,NULL,&c->url)!=WEB_URL_OK||
       c->url.scheme!=scheme)return fail(c,WEB_HTTP_POLICY);
    if(io->now_us(io->context,&now)||now>UINT64_MAX-timeout)return fail(c,WEB_HTTP_TIMEOUT);
    c->io=*io;c->method=method;c->body=body;c->capacity=capacity;
    c->deadline=now+timeout;c->last_now=now;c->result=WEB_HTTP_MORE;c->state=SEND;
    int e=request(c);return e?fail(c,e):WEB_HTTP_MORE;
}
int web_http_begin(web_http_client *c,const web_http_io *io,enum web_http_method method,
                   const char *url,size_t url_len,unsigned char *body,size_t capacity,uint64_t timeout) {
    return begin(c,io,method,url,url_len,body,capacity,timeout,WEB_URL_HTTP);
}
int web_http_begin_tls(web_http_client *c,const web_http_io *io,enum web_http_method method,
                       const char *url,size_t url_len,unsigned char *body,size_t capacity,uint64_t timeout) {
    return begin(c,io,method,url,url_len,body,capacity,timeout,WEB_URL_HTTPS);
}
static int number(const char *s,size_t n,unsigned base,size_t *value) {
    size_t v=0;
    if(!n)return WEB_HTTP_INVALID;
    for(size_t i=0;i<n;i++) {
        unsigned char x=lower((unsigned char)s[i]);unsigned d;
        if(x>='0'&&x<='9')d=x-'0';else if(x>='a'&&x<='f')d=x-'a'+10u;else return WEB_HTTP_INVALID;
        if(d>=base)return WEB_HTTP_INVALID;
        if(v>(SIZE_MAX-d)/base)return WEB_HTTP_LIMIT;
        v=v*base+d;
    }
    *value=v;return 0;
}
static int ows(unsigned char ch){return ch==' '||ch=='\t';}
static int content_type(web_http_client *c,const char *v,size_t n) {
    size_t i=0,j;
    while(i<n&&token((unsigned char)v[i]))++i;
    if(!i||i==n||v[i++]!='/')return WEB_HTTP_INVALID;
    j=i;while(i<n&&token((unsigned char)v[i]))++i;
    if(i==j)return WEB_HTTP_INVALID;
    int e=copy_lower(c->response.mime,sizeof(c->response.mime),v,i);if(e)return e;
    while(i<n) {
        while(i<n&&ows((unsigned char)v[i]))++i;
        if(i==n)break;
        if(v[i++]!=';')return WEB_HTTP_INVALID;
        while(i<n&&ows((unsigned char)v[i]))++i;
        size_t start=i;while(i<n&&token((unsigned char)v[i]))++i;
        size_t name_len=i-start;
        if(!name_len)return WEB_HTTP_INVALID;
        while(i<n&&ows((unsigned char)v[i]))++i;
        if(i==n||v[i++]!='=')return WEB_HTTP_INVALID;
        while(i<n&&ows((unsigned char)v[i]))++i;
        int quoted=i<n&&v[i]=='"';if(quoted)++i;
        j=i;
        if(quoted){while(i<n&&v[i]!='"'&&v[i]!='\\')++i;if(i==n||v[i]!='"')return WEB_HTTP_INVALID;}
        else while(i<n&&token((unsigned char)v[i]))++i;
        size_t len=i-j;
        if(!len)return WEB_HTTP_INVALID;
        if(eq(v+start,name_len,"charset")){
            if(c->response.charset[0])return WEB_HTTP_INVALID;
            for(size_t k=j;k<i;k++)if(!token((unsigned char)v[k]))return WEB_HTTP_INVALID;
            e=copy_lower(c->response.charset,sizeof(c->response.charset),v+j,len);if(e)return e;
        }
        if(quoted)++i;
    }
    return 0;
}
static int field(web_http_client *c,const char *l,size_t n,int trailer) {
    size_t colon=0;
    while(colon<n&&token((unsigned char)l[colon]))++colon;
    if(!colon||colon==n||l[colon]!=':')return WEB_HTTP_INVALID;
    size_t start=colon+1,end=n;
    while(start<end&&ows((unsigned char)l[start]))++start;
    while(end>start&&ows((unsigned char)l[end-1]))--end;
    const char *v=l+start;size_t len=end-start;
    int length=eq(l,colon,"content-length"),transfer=eq(l,colon,"transfer-encoding");
    int encoding=eq(l,colon,"content-encoding"),type=eq(l,colon,"content-type"),location=eq(l,colon,"location");
    if(trailer) return (length||transfer||encoding||type||location||eq(l,colon,"host")||
        eq(l,colon,"connection")||eq(l,colon,"trailer")||eq(l,colon,"upgrade"))?WEB_HTTP_INVALID:0;
    if(length) {
        if(c->cl++||c->te)return WEB_HTTP_INVALID;
        return number(v,len,10,&c->remaining);
    }
    if(transfer) {
        if(c->te++||c->cl)return WEB_HTTP_INVALID;
        return eq(v,len,"chunked")?0:WEB_HTTP_UNSUPPORTED;
    }
    if(encoding) {
        if(c->ce++)return WEB_HTTP_INVALID;
        return eq(v,len,"identity")?0:WEB_HTTP_UNSUPPORTED;
    }
    if(type) {
        if(c->ct++)return WEB_HTTP_INVALID;
        return content_type(c,v,len);
    }
    if(location) {
        if(c->loc++||!len)return WEB_HTTP_INVALID;
        if(len>=sizeof(c->response.location))return WEB_HTTP_LIMIT;
        memcpy(c->response.location,v,len);c->response.location[len]=0;
    }
    return 0;
}
static int end_headers(web_http_client *c) {
    unsigned s=c->response.status;
    if(s>=100&&s<200) {
        if(s==101||c->cl||c->te)return WEB_HTTP_UNSUPPORTED;
        if(++c->infos>4)return WEB_HTTP_LIMIT;
        memset(&c->response,0,sizeof(c->response));c->cl=c->te=c->ce=c->ct=c->loc=0;
        c->remaining=0;c->state=STATUS;return WEB_HTTP_MORE;
    }
    if(s==204&&(c->cl||c->te))return WEB_HTTP_INVALID;
    if(c->method==WEB_HTTP_HEAD||s==204||s==304)return done(c);
    c->in_body=1;
    if(c->te)c->state=CHUNK_SIZE;
    else if(c->cl){
        if(c->remaining>c->capacity)return WEB_HTTP_LIMIT;
        if(!c->remaining)return done(c);
        c->state=FIXED;
    }else c->state=EOF_BODY;
    return WEB_HTTP_MORE;
}
/* A header line past WEB_HTTP_LINE_MAX: a field the client never reads
   (Content-Security-Policy, Set-Cookie…) whose name is whole and valid may
   go on, unread, to its end. The fields that frame or describe the response
   must fit, and so must every trailer. */
static int long_field(const web_http_client *c) {
    static const char *const read[]={"content-length","transfer-encoding","content-encoding",
                                     "content-type","location"};
    size_t colon=0;
    if(c->state!=HEADER)return 0;
    while(colon<c->line_len&&token((unsigned char)c->line[colon]))++colon;
    if(!colon||colon==c->line_len||c->line[colon]!=':')return 0;
    for(size_t i=0;i<sizeof(read)/sizeof(*read);++i)if(eq(c->line,colon,read[i]))return 0;
    return 1;
}
static int line_complete(web_http_client *c) {
    const char *l=c->line;size_t n=c->line_len;int e=0;
    if(c->skip) {
        c->skip=0;c->line_len=0;
        return ++c->fields>64?WEB_HTTP_LIMIT:WEB_HTTP_MORE;
    }
    c->line[n]=0;
    if(c->state==STATUS) {
        if(n<13||memcmp(l,"HTTP/1.1 ",9)||l[9]<'1'||l[9]>'5'||l[10]<'0'||l[10]>'9'||
           l[11]<'0'||l[11]>'9'||l[12]!=' ')return WEB_HTTP_INVALID;
        c->response.status=(unsigned)(l[9]-'0')*100u+(unsigned)(l[10]-'0')*10u+(unsigned)(l[11]-'0');
        c->state=HEADER;e=WEB_HTTP_MORE;
    } else if(c->state==HEADER||c->state==TRAILER) {
        if(!n)e=c->state==TRAILER?done(c):end_headers(c);
        else if(++c->fields>64)e=WEB_HTTP_LIMIT;
        else {e=field(c,l,n,c->state==TRAILER);if(!e)e=WEB_HTTP_MORE;}
    } else {
        /* Chunk extensions are deliberately not supported in this MVP. */
        if(++c->chunk_count>8192)return WEB_HTTP_LIMIT;
        e=number(l,n,16,&c->remaining);
        if(!e){
            if(c->remaining>c->capacity-c->used)return WEB_HTTP_LIMIT;
            c->state=c->remaining?CHUNK_BODY:TRAILER;e=WEB_HTTP_MORE;
        }
    }
    c->line_len=0;return e;
}
static int consume(web_http_client *c,unsigned char ch) {
    if(c->state==FIXED||c->state==EOF_BODY||c->state==CHUNK_BODY) {
        if(c->used==c->capacity)return WEB_HTTP_LIMIT;
        c->body[c->used++]=ch;
        if(c->state!=EOF_BODY&&!--c->remaining) {
            if(c->state==FIXED)return done(c);
            c->state=CHUNK_CR;
        }
        return WEB_HTTP_MORE;
    }
    if(c->state==CHUNK_CR) {
        if(ch!='\r')return WEB_HTTP_INVALID;
        c->state=CHUNK_LF;return WEB_HTTP_MORE;
    }
    if(c->state==CHUNK_LF) {
        if(ch!='\n')return WEB_HTTP_INVALID;
        c->state=CHUNK_SIZE;return WEB_HTTP_MORE;
    }
    if(c->state==STATUS||c->state==HEADER||c->state==TRAILER) {
        if(++c->headers>WEB_HTTP_HEADER_MAX)return WEB_HTTP_LIMIT;
    }
    if(c->cr) {
        c->cr=0;
        return ch=='\n'?line_complete(c):WEB_HTTP_INVALID;
    }
    if(ch=='\r'){c->cr=1;return WEB_HTTP_MORE;}
    if(ch<32&&ch!='\t')return WEB_HTTP_INVALID;
    if(ch==127)return WEB_HTTP_INVALID;
    if(c->skip)return WEB_HTTP_MORE;
    if(c->line_len>=WEB_HTTP_LINE_MAX) {
        if(!long_field(c))return WEB_HTTP_LIMIT;
        c->skip=1;return WEB_HTTP_MORE;
    }
    c->line[c->line_len++]=(char)ch;return WEB_HTTP_MORE;
}
int web_http_step(web_http_client *c) {
    uint64_t now;unsigned char buf[WEB_HTTP_IO_MAX];
    if(!c||!c->state)return WEB_HTTP_INVALID;
    if(c->state==FINISHED||c->state==FAILED)return c->result;
    if(c->io.cancelled(c->io.context))return fail(c,WEB_HTTP_CANCELLED);
    if(c->io.now_us(c->io.context,&now)||now<c->last_now||now>=c->deadline)return fail(c,WEB_HTTP_TIMEOUT);
    c->last_now=now;
    if(c->state==SEND){
        size_t n=c->request_len-c->sent;if(n>WEB_HTTP_IO_MAX)n=WEB_HTTP_IO_MAX;
        int r=c->io.send(c->io.context,(const unsigned char*)c->request+c->sent,n);
        if(r==WEB_HTTP_IO_WAIT)return WEB_HTTP_MORE;
        if(r<=0||(size_t)r>n)return fail(c,WEB_HTTP_TRANSPORT);
        c->sent+=(size_t)r;if(c->sent==c->request_len)c->state=STATUS;
        return WEB_HTTP_MORE;
    }
    int r=c->io.recv(c->io.context,buf,sizeof(buf));
    if(r==WEB_HTTP_IO_WAIT)return WEB_HTTP_MORE;
    if(r<0||(size_t)r>sizeof(buf))return fail(c,WEB_HTTP_TRANSPORT);
    if(!r)return c->state==EOF_BODY?done(c):fail(c,WEB_HTTP_TRUNCATED);
    if((size_t)r>WEB_HTTP_WIRE_MAX-c->wire)return fail(c,WEB_HTTP_LIMIT);
    c->wire+=(size_t)r;
    for(int i=0;i<r;i++){
        int e=consume(c,buf[i]);
        if(e<0)return fail(c,e);
        /* Reject pipelined or extra bytes already received; never reuse socket. */
        if(e==WEB_HTTP_DONE)return i+1==r?e:fail(c,WEB_HTTP_INVALID);
    }
    return WEB_HTTP_MORE;
}
int web_http_redirect(const web_http_client *c,const struct web_url *doc,
                      int resource,unsigned hops,struct web_url *out) {
    if(!c||!out||!doc||c->state!=FINISHED||!c->response.location[0])return WEB_HTTP_INVALID;
    unsigned s=c->response.status;
    if(s!=301&&s!=302&&s!=303&&s!=307&&s!=308)return WEB_HTTP_INVALID;
    struct web_url target;
    if(web_url_parse(c->response.location,strlen(c->response.location),&c->url,&target)!=WEB_URL_OK||
       web_url_check(resource?WEB_URL_RESOURCE_REDIRECT:WEB_URL_NAV_REDIRECT,doc,&c->url,&target,hops)!=WEB_URL_OK)
        return WEB_HTTP_POLICY;
    /* Policy may authorize HTTPS as a location, but begin() refuses it until production TLS. */
    *out=target;return 0;
}
