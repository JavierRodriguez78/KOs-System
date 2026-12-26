#ifndef KOS_USER_PIPE_H
#define KOS_USER_PIPE_H
#include <kos/user_syscall.h>
#define KOS_PIPE_NAME_BYTES 32u
#define KOS_PIPE_LIMIT 8u
#define KOS_PIPE_MIN_CAPACITY 256u
#define KOS_PIPE_MAX_CAPACITY 8192u
#define KOS_PIPE_DEFAULT_CAPACITY 4096u
#define KOS_PIPE_LIST 1u
#define KOS_PIPE_CREATE 2u
#define KOS_PIPE_REMOVE 3u
typedef struct kos_pipe_request {
    uint32_t size, capacity;
    char name[KOS_PIPE_NAME_BYTES];
} kos_pipe_request_t;
typedef struct kos_pipe_entry {
    uint32_t capacity;
    char name[KOS_PIPE_NAME_BYTES];
} kos_pipe_entry_t;
typedef struct kos_pipe_snapshot {
    uint32_t size, count;
    kos_pipe_entry_t entries[KOS_PIPE_LIMIT];
} kos_pipe_snapshot_t;
#ifdef __cplusplus
static_assert(sizeof(kos_pipe_request_t)==40 && sizeof(kos_pipe_snapshot_t)==296,"pipe ABI layout");
#else
_Static_assert(sizeof(kos_pipe_request_t)==40 && sizeof(kos_pipe_snapshot_t)==296,"pipe ABI layout");
#endif
static inline int kos_pipe_char(char c) {
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_';
}
static inline int kos_pipe_equal(const char* a,const char* b) {
    for(uint32_t i=0;i<KOS_PIPE_NAME_BYTES;++i){if(a[i]!=b[i])return 0;if(!a[i])return 1;}return 0;
}
/* Canonical NUL termination, no truncation, slash, whitespace or spare data. */
static inline int kos_pipe_name_valid(const char name[KOS_PIPE_NAME_BYTES]) {
    uint32_t i=0;
    for(;i<KOS_PIPE_NAME_BYTES&&name[i];++i) if(!kos_pipe_char(name[i]))return 0;
    if(!i||i==KOS_PIPE_NAME_BYTES)return 0;
    for(;i<KOS_PIPE_NAME_BYTES;++i)if(name[i])return 0;
    return !kos_pipe_equal(name,"shell-input");
}
static inline int kos_pipe_request_valid(uint32_t op,const kos_pipe_request_t* r) {
    return r && r->size==sizeof(*r) && kos_pipe_name_valid(r->name) &&
        ((op==KOS_PIPE_CREATE && r->capacity>=KOS_PIPE_MIN_CAPACITY && r->capacity<=KOS_PIPE_MAX_CAPACITY) ||
         (op==KOS_PIPE_REMOVE && r->capacity==0));
}
static inline int kos_pipe_parse_capacity(const char* s,uint32_t* out){
    uint32_t n=0;if(!s||!*s||!out)return 0;
    for(;*s;++s){if(*s<'0'||*s>'9')return 0;uint32_t d=*s-'0';
        if(n>KOS_PIPE_MAX_CAPACITY/10u||(n==KOS_PIPE_MAX_CAPACITY/10u&&d>KOS_PIPE_MAX_CAPACITY%10u))return 0;
        n=n*10u+d;}
    if(n<KOS_PIPE_MIN_CAPACITY)return 0;
    *out=n;return 1;
}
static inline int kos_pipe_build_name(kos_pipe_request_t* r,const char* s){
    if(!r||!s)return 0;
    uint32_t i=0;for(;i<KOS_PIPE_NAME_BYTES&&s[i];++i)r->name[i]=s[i];
    if(i==KOS_PIPE_NAME_BYTES)return 0;
    for(;i<KOS_PIPE_NAME_BYTES;++i)r->name[i]=0;
    return kos_pipe_name_valid(r->name);
}
#endif
