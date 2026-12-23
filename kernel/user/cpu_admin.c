#include <kos/cpu_admin_command.h>
#include <kos/user_syscall.h>
static volatile uint32_t parsed_operation;
static int32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
static int write_line(const char* p,unsigned n) {
    while(n) {
        unsigned size=n>KOS_SC_MAX_WRITE?KOS_SC_MAX_WRITE:n,tries=0;
        for(;;) {
            int32_t r=call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)p,size);
            if(r==(int32_t)size)break;
            if(r!=KOS_SC_E_AGAIN||++tries>200||call(KOS_SC_SLEEP_TICKS,1,0,0)!=KOS_SC_OK)return 0;
        }
        p+=size;n-=size;
    }
    return 1;
}
static int msg(const char* p,int code) {
    unsigned n=0;while(p[n])++n;return write_line(p,n)?code:2;
}
int main(int argc,char** argv) {
    uint16_t cs;__asm__ volatile ("movw %%cs, %0":"=r"(cs));if((cs&3)!=3)return 2;
    kos_cpu_admin_request_t req;
    parsed_operation=kos_cpu_admin_parse(KOS_CPU_ADAPT,argc,(const char*const*)argv,&req);
    int32_t r=call(KOS_SC_CPU_ADMIN,0,0,0);
    if(r==KOS_SC_E_ACCESS)return msg(KOS_CPU_ADAPT?"cpuadapt: denied (root foreground required)\n":"cpuquota: denied (root foreground required)\n",3);
    return r==KOS_SC_OK?0:msg("CPU administration: unavailable\n",2);
}
