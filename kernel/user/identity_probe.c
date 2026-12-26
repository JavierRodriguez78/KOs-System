#include <kos/user_syscall.h>
#include <lib/libc/string.h>
static int32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
int main(int argc,char** argv){
    uint16_t cs;
    __asm__ volatile ("movw %%cs,%0":"=r"(cs));
    if((cs&3)!=3||argc!=2)return 1;
    kos_user_identity_t identity;
    memset(&identity,0xa5,sizeof(identity));
    uint32_t addr=(uint32_t)(uintptr_t)&identity;
    const uint32_t expected=strcmp(argv[1],"root")==0?0:1001;
    if(call(KOS_SC_SELF_IDENTITY,addr,sizeof(identity)-1,0)!=KOS_SC_E_ARGUMENT||
       call(KOS_SC_SELF_IDENTITY,addr,sizeof(identity)+1,0)!=KOS_SC_E_ARGUMENT||
       call(KOS_SC_SELF_IDENTITY,addr,sizeof(identity),1001)!=KOS_SC_E_ARGUMENT||
       call(KOS_SC_SELF_IDENTITY,0,sizeof(identity),0)!=KOS_SC_E_ADDRESS||
       call(KOS_SC_SELF_IDENTITY,0xc0000000u,sizeof(identity),0)!=KOS_SC_E_ADDRESS)return 2;
    for(uint32_t i=0;i<sizeof(identity);++i)if(((uint8_t*)&identity)[i]!=0xa5)return 3;
    if(call(KOS_SC_SELF_IDENTITY,addr,sizeof(identity),0)!=KOS_SC_OK||
       identity.size!=sizeof(identity)||identity.uid!=expected||identity.gid!=expected||
       !identity.name[0]||identity.name[31]||strcmp(identity.name,argv[1]))return 4;
    for(uint32_t i=strlen(argv[1]);i<sizeof(identity.name);++i)if(identity.name[i])return 5;
    kos_user_process_info_t info={0};
    if(call(KOS_SC_PROCESS_INFO,(uint32_t)(uintptr_t)&info,sizeof(info),0)!=0||
       info.uid!=identity.uid||info.gid!=identity.gid)return 6;
    static const char pass[]="SELF IDENTITY ABI PASS\n";
    return call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)(uintptr_t)pass,sizeof(pass)-1)<0;
}
