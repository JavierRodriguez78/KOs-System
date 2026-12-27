#ifndef KOS_USER_ACCOUNT_ADMIN_H
#define KOS_USER_ACCOUNT_ADMIN_H
#include <kos/user_syscall.h>
#define KOS_ACCOUNT_ADD 1u
#define KOS_ACCOUNT_PASSWD 2u
#define KOS_ACCOUNT_SU 3u
#define KOS_ACCOUNT_LOGOUT 4u
#define KOS_ACCOUNT_SECRET 32u
typedef struct kos_account_request {
    uint32_t size, op;
    char name[KOS_SC_IDENTITY_NAME];
    char current[KOS_ACCOUNT_SECRET], password[KOS_ACCOUNT_SECRET];
} kos_account_request_t;
static inline void kos_account_wipe(void *p, uint32_t bytes) {
    volatile unsigned char *b=(volatile unsigned char*)p;
    while(bytes--) *b++=0;
}
static inline int kos_account_string(const char *s, uint32_t n, int name, int empty) {
    uint32_t i=0;
    for (;i<n && s[i];++i) {
        unsigned char c=(unsigned char)s[i];
        if(name ? !((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'||c=='-') : (c<32||c>126))return 0;
    }
    if(i==n||(!i&&!empty))return 0;
    if(name && i && !(s[0]>='a'&&s[0]<='z'))return 0;
    for(;i<n;++i)if(s[i])return 0;
    return 1;
}
static inline int kos_account_request_valid(const kos_account_request_t *r) {
    return r && r->size==sizeof(*r) && (r->op==KOS_ACCOUNT_ADD||r->op==KOS_ACCOUNT_PASSWD||r->op==KOS_ACCOUNT_SU||r->op==KOS_ACCOUNT_LOGOUT) &&
        kos_account_string(r->name,sizeof(r->name),1,0) &&
        kos_account_string(r->current,sizeof(r->current),0,1)&&
        kos_account_string(r->password,sizeof(r->password),0,r->op==KOS_ACCOUNT_LOGOUT) &&
        (r->op==KOS_ACCOUNT_PASSWD||!r->current[0]) &&
        (r->op!=KOS_ACCOUNT_LOGOUT||!r->password[0]);
}
#ifdef __cplusplus
static_assert(sizeof(kos_account_request_t)==104,"account request ABI");
#else
_Static_assert(sizeof(kos_account_request_t)==104,"account request ABI");
#endif
#endif
