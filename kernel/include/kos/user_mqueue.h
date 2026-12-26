#ifndef KOS_USER_MQUEUE_H
#define KOS_USER_MQUEUE_H
#include <kos/user_syscall.h>
#define KOS_MQ_NAME_BYTES 32u
#define KOS_MQ_LIMIT 8u
#define KOS_MQ_MAX_MESSAGES 64u
#define KOS_MQ_MAX_MESSAGE_BYTES 1024u
#define KOS_MQ_MAX_QUEUE_BYTES 16384u
#define KOS_MQ_MAX_SESSION_BYTES 65536u
#define KOS_MQ_DEFAULT_MESSAGES 64u
#define KOS_MQ_DEFAULT_MESSAGE_BYTES 256u
#define KOS_MQ_LIST 1u
#define KOS_MQ_CREATE 2u
#define KOS_MQ_REMOVE 3u
typedef struct kos_mq_request {
    uint32_t size, max_messages, max_message_bytes;
    char name[KOS_MQ_NAME_BYTES];
} kos_mq_request_t;
typedef struct kos_mq_entry {
    uint32_t max_messages, max_message_bytes, message_count;
    char name[KOS_MQ_NAME_BYTES];
} kos_mq_entry_t;
typedef struct kos_mq_snapshot {
    uint32_t size, count, reserved_bytes, max_bytes;
    kos_mq_entry_t entries[KOS_MQ_LIMIT];
} kos_mq_snapshot_t;
#ifdef __cplusplus
static_assert(sizeof(kos_mq_request_t)==44 && sizeof(kos_mq_snapshot_t)==368,"queue ABI layout");
#else
_Static_assert(sizeof(kos_mq_request_t)==44 && sizeof(kos_mq_snapshot_t)==368,"queue ABI layout");
#endif
static inline int kos_mq_char(char c) {
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_';
}
static inline int kos_mq_equal(const char* a,const char* b) {
    for(uint32_t i=0;i<KOS_MQ_NAME_BYTES;++i){if(a[i]!=b[i])return 0;if(!a[i])return 1;}return 0;
}
static inline int kos_mq_name_valid(const char name[KOS_MQ_NAME_BYTES]) {
    uint32_t i=0;
    for(;i<KOS_MQ_NAME_BYTES&&name[i];++i)if(!kos_mq_char(name[i]))return 0;
    if(!i||i==KOS_MQ_NAME_BYTES)return 0;
    for(;i<KOS_MQ_NAME_BYTES;++i)if(name[i])return 0;
    return 1;
}
static inline int kos_mq_limits_valid(uint32_t n,uint32_t bytes) {
    return n && n<=KOS_MQ_MAX_MESSAGES && bytes && bytes<=KOS_MQ_MAX_MESSAGE_BYTES &&
        n*bytes<=KOS_MQ_MAX_QUEUE_BYTES;
}
static inline int kos_mq_request_valid(uint32_t op,const kos_mq_request_t* r) {
    return r && r->size==sizeof(*r) && kos_mq_name_valid(r->name) &&
        ((op==KOS_MQ_CREATE && kos_mq_limits_valid(r->max_messages,r->max_message_bytes)) ||
         (op==KOS_MQ_REMOVE && !r->max_messages && !r->max_message_bytes));
}
static inline int kos_mq_parse(const char* s,uint32_t max,uint32_t* out){
    uint32_t n=0;if(!s||!*s||!out)return 0;
    for(;*s;++s){if(*s<'0'||*s>'9')return 0;uint32_t d=*s-'0';
        if(n>max/10u||(n==max/10u&&d>max%10u))return 0;
        n=n*10u+d;}
    if(!n)return 0;
    *out=n;return 1;
}
static inline int kos_mq_build_name(kos_mq_request_t* r,const char* s){
    if(!r||!s)return 0;
    uint32_t i=0;for(;i<KOS_MQ_NAME_BYTES&&s[i];++i)r->name[i]=s[i];
    if(i==KOS_MQ_NAME_BYTES)return 0;
    for(;i<KOS_MQ_NAME_BYTES;++i)r->name[i]=0;
    return kos_mq_name_valid(r->name);
}
#endif
