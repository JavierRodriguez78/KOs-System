#pragma once
#include "gfx_demo_runtime.h"
#include <kos/user_account_admin.h>
#include <kos/user_media.h>
static inline int read_secret(const char *prompt, char *out) {
    kos_puts(prompt);
    uint32_t n=0;int overflow=0;
    const uint32_t start=kos_uptime_ms();
    while(kos_uptime_ms()-start < 120000u) {
        int32_t ch=kos_user_media_call(KOS_SC_CONSOLE_READ,KOS_SC_STDIN,0,0);
        if(ch==KOS_SC_E_AGAIN) { kos_sleep_ms(10); continue; }
        if(ch<0||ch==27)return 0;
        if(ch=='\n') { kos_puts("\n"); return n!=0&&!overflow; }
        if(ch=='\b') { if(!overflow&&n)out[--n]=0; continue; }
        if(ch>=32&&ch<=126) {
            if(n+1>=KOS_ACCOUNT_SECRET){overflow=1;continue;}
            out[n++]=(char)ch;
        }
    }
    return 0;
}
static inline int account_main(uint32_t op) {
    uint16_t cs; __asm__ volatile ("movw %%cs,%0":"=r"(cs));
    if((cs&3)!=3)return 2;
    int argc=kos_argc();
    kos_user_identity_t identity={0};
    if(kos_user_media_call(KOS_SC_SELF_IDENTITY,(uint32_t)(uintptr_t)&identity,sizeof(identity),0)!=KOS_SC_OK)return 1;
    const char *target=argc==2?(const char*)kos_argv(1):identity.name;
    if((op==KOS_ACCOUNT_ADD&&argc!=2)||(op==KOS_ACCOUNT_PASSWD&&argc!=1&&argc!=2)){
        kos_puts(op==KOS_ACCOUNT_ADD?"Usage: adduser NAME\n":"Usage: passwd [NAME]\n");return 1;
    }
    kos_account_request_t r={0};char confirm[KOS_ACCOUNT_SECRET]={0};int result=1;
    r.size=sizeof(r);r.op=op;
    uint32_t n=0;while(target[n]&&n+1<sizeof(r.name)){r.name[n]=target[n];++n;}
    if(target[n]||!kos_account_string(r.name,sizeof(r.name),1,0)) {kos_puts("Invalid account name\n");goto done;}
    if((op==KOS_ACCOUNT_ADD&&identity.uid!=0)||(identity.uid!=0&&strcmp(identity.name,r.name))) {
        kos_puts("Account administration: permission denied\n");goto done;
    }
    if(op==KOS_ACCOUNT_PASSWD&&identity.uid!=0&&!read_secret("Current password: ",r.current))goto cancelled;
    if(!read_secret("New password: ",r.password)||!read_secret("Repeat password: ",confirm))goto cancelled;
    if(strcmp(r.password,confirm)) {kos_puts("Passwords do not match\n");goto done;}
    if(kos_user_media_call(KOS_SC_ACCOUNT_ADMIN,(uint32_t)(uintptr_t)&r,sizeof(r),0)!=KOS_SC_OK) {
        kos_puts("Account administration: request denied\n");goto done;
    }
    result=0;goto done;
cancelled:
    kos_puts("\nAccount administration: cancelled\n");
done:
    kos_account_wipe(&r,sizeof(r));kos_account_wipe(confirm,sizeof(confirm));
    return result;
}
