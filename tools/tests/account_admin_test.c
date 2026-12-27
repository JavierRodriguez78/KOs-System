#include <kos/user_account_admin.h>
#include <assert.h>
#include <string.h>
int main(void) {
    kos_account_request_t r={0};r.size=sizeof(r);r.op=KOS_ACCOUNT_ADD;
    strcpy(r.name,"alice");strcpy(r.password,"test");
    assert(kos_account_request_valid(&r));
    r.name[7]='x';assert(!kos_account_request_valid(&r));r.name[7]=0;
    r.name[0]='A';assert(!kos_account_request_valid(&r));r.name[0]='a';
    r.current[0]='x';assert(!kos_account_request_valid(&r));r.op=KOS_ACCOUNT_PASSWD;
    assert(kos_account_request_valid(&r));
    memset(r.password,'a',sizeof(r.password));assert(!kos_account_request_valid(&r));
    memset(r.password,0,sizeof(r.password));memset(r.current,0,sizeof(r.current));
    r.op=KOS_ACCOUNT_SU;assert(!kos_account_request_valid(&r));
    strcpy(r.password,"test");assert(kos_account_request_valid(&r));
    r.op=KOS_ACCOUNT_LOGOUT;assert(!kos_account_request_valid(&r));
    memset(r.password,0,sizeof(r.password));assert(kos_account_request_valid(&r));
    r.current[0]='x';assert(!kos_account_request_valid(&r));
    kos_account_wipe(&r,sizeof(r));for(unsigned i=0;i<sizeof(r);++i)assert(!((unsigned char*)&r)[i]);
    return 0;
}
