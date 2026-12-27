#pragma once
#include "account_admin_app.h"
static int session_control_main(uint32_t op) {
    uint16_t cs; __asm__ volatile ("movw %%cs,%0":"=r"(cs));
    if((cs&3)!=3)return 2;
    const int su=op==KOS_ACCOUNT_SU;
    if(kos_argc()!=(su?2:1)) {
        kos_puts(su?"Usage: su NAME (password entered privately)\n":"Usage: logout\n");
        return 1;
    }
    kos_user_identity_t identity={0};
    if(kos_user_media_call(KOS_SC_SELF_IDENTITY,(uint32_t)(uintptr_t)&identity,sizeof(identity),0)!=KOS_SC_OK)return 1;
    kos_account_request_t r={0};
    r.size=sizeof(r);r.op=op;
    const char* name=su?(const char*)kos_argv(1):identity.name;
    uint32_t n=0;while(name[n]&&n+1<sizeof(r.name)){r.name[n]=name[n];++n;}
    int result=1;
    if(name[n]||!kos_account_string(r.name,sizeof(r.name),1,0))kos_puts("Invalid account name\n");
    else if(su&&!read_secret("Password: ",r.password))kos_puts("\nSession control: cancelled\n");
    else if(kos_user_media_call(KOS_SC_ACCOUNT_ADMIN,(uint32_t)(uintptr_t)&r,sizeof(r),0)!=KOS_SC_OK)
        kos_puts("Session control: request denied\n");
    else result=0;
    kos_account_wipe(&r,sizeof(r));
    return result;
}
