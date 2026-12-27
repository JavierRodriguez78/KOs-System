#ifndef KOS_WEB_HTTP_H
#define KOS_WEB_HTTP_H
#include "web_url.h"
#include <stdint.h>
#include <stddef.h>

#define WEB_HTTP_BODY_MAX (1024u*1024u)
#define WEB_HTTP_LINE_MAX 1200u
/* Cumulative status, header and trailer bytes: counted, never stored (#174:
   sites send several KiB of Content-Security-Policy and cookies) */
#define WEB_HTTP_HEADER_MAX 32768u
#define WEB_HTTP_WIRE_MAX (2u*1024u*1024u)
#define WEB_HTTP_IO_MAX 512u
#define WEB_HTTP_IO_WAIT (-1)
enum web_http_result { WEB_HTTP_MORE=1, WEB_HTTP_DONE=0, WEB_HTTP_INVALID=-2,
    WEB_HTTP_LIMIT=-3, WEB_HTTP_UNSUPPORTED=-4, WEB_HTTP_TIMEOUT=-5,
    WEB_HTTP_CANCELLED=-6, WEB_HTTP_TRANSPORT=-7, WEB_HTTP_TRUNCATED=-8, WEB_HTTP_POLICY=-9 };
enum web_http_method { WEB_HTTP_GET=1, WEB_HTTP_HEAD };

typedef struct {
    void *context;
    /* Each call is nonblocking, with max 512 bytes. recv 0 is orderly EOF;
       aborts or truncated authenticated transports must report a negative error. */
    int (*send)(void *,const unsigned char *,size_t);
    int (*recv)(void *,unsigned char *,size_t);
    int (*now_us)(void *,uint64_t *);
    int (*cancelled)(void *);
} web_http_io;

typedef struct {
    unsigned status;
    char mime[96],charset[48],location[WEB_URL_INPUT_MAX+1];
    size_t body_len;
} web_http_response;

typedef struct {
    web_http_io io;
    struct web_url url;
    web_http_response response;
    unsigned char *body;
    size_t capacity,used,remaining,request_len,sent,line_len,wire,headers;
    uint64_t deadline,last_now;
    unsigned state,method,cr,fields,infos,cl,te,ce,ct,loc,chunk_count;
    unsigned skip;      /* the rest of a long header field the client does not read */
    unsigned in_body;   /* the final response's headers were read: a LIMIT is the body's */
    int result;
    char request[WEB_URL_INPUT_MAX+256],line[WEB_HTTP_LINE_MAX+1];
} web_http_client;

/* This laboratory entry point accepts HTTP only on a caller-owned controlled
   transport. HTTPS is refused until an authenticated production TLS adapter
   exists. The caller must enforce connection scope and close/cancel every
   transport on terminal result. No DNS, sockets, redirect I/O or global state.
   Body is private staging storage until DONE; on error body_len is zero.
   max lifetime 30s; one read or write of <=512 bytes per step. */
int web_http_begin(web_http_client *,const web_http_io *,enum web_http_method,
                   const char *url,size_t url_len,unsigned char *body,size_t capacity,
                   uint64_t timeout_us);
/* HTTPS (#171): only over a TLS client whose handshake verified the URL's
   host (web_tls.c, strict mode); io carries that session's plaintext. recv
   0 must mean the peer's close_notify: a TCP close without it is an error,
   so a close-delimited body is authenticated. */
int web_http_begin_tls(web_http_client *,const web_http_io *,enum web_http_method,
                       const char *url,size_t url_len,unsigned char *body,size_t capacity,
                       uint64_t timeout_us);
int web_http_step(web_http_client *);
/* Resolve and authorize exactly one redirect; no I/O. Caller retains first
   initiating document and increments hops; use new connection for every hop. */
int web_http_redirect(const web_http_client *,const struct web_url *document,
                      int subresource,unsigned hops,struct web_url *out);
#endif
