#include <lib/libc/string.h>
#include <kos/user_account_admin.h>
#include <kos/user_media.h>
int main(void){
    kos_account_request_t r={0};r.size=sizeof(r);r.op=KOS_ACCOUNT_ADD;
    memcpy(r.name,"intruder",9);memcpy(r.password,"notapassword",13);
    int32_t rc=kos_user_media_call(KOS_SC_ACCOUNT_ADMIN,(uint32_t)(uintptr_t)&r,sizeof(r),0);
    kos_account_wipe(&r,sizeof(r));
    if(rc!=KOS_SC_E_ACCESS)return 1;
    r.size=sizeof(r);r.op=KOS_ACCOUNT_SU;
    memcpy(r.name,"root",5);memcpy(r.password,"notapassword",13);
    rc=kos_user_media_call(KOS_SC_ACCOUNT_ADMIN,(uint32_t)(uintptr_t)&r,sizeof(r),0);
    kos_account_wipe(&r,sizeof(r));
    if(rc!=KOS_SC_E_ACCESS)return 2;
    r.size=sizeof(r);r.op=KOS_ACCOUNT_LOGOUT;memcpy(r.name,"root",5);
    rc=kos_user_media_call(KOS_SC_ACCOUNT_ADMIN,(uint32_t)(uintptr_t)&r,sizeof(r),0);
    kos_account_wipe(&r,sizeof(r));
    if(rc!=KOS_SC_E_ACCESS)return 3;
    static const char pass[]="UNGRANTED ACCOUNT ABI DENIED\n";
    return kos_user_media_call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)(uintptr_t)pass,sizeof(pass)-1)<0;
}
