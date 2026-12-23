#include <kos/cpuload_command.h>
#include <kos/user_process_monitor.h>
static volatile uint32_t work_seed=0x9E3779B9u;
static int32_t call(uint32_t op,uint32_t a) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,0,0);
}
int main(int argc,char** argv) {
    (void)argv;
    uint16_t cs; __asm__ volatile("movw %%cs, %0":"=r"(cs));
    if ((cs&3)!=3 || argc!=1) return 1;
    uint32_t x=work_seed, report=0;
    for (;;) {
        int32_t step=call(KOS_SC_CPU_LOAD_STEP,report);
        report=0;
        if (step==KOS_SC_E_TIMEOUT) { work_seed=x; return 0; }
        if (step<0) return 2;
        if (step>0) {
            uint32_t ticks=(uint32_t)step;
            if (ticks>KOS_USER_SLEEP_MAX) ticks=KOS_USER_SLEEP_MAX;
            if (call(KOS_SC_SLEEP_TICKS,ticks)!=KOS_SC_OK) return 3;
            continue;
        }
        for (uint32_t i=0;i<KOS_CPULOAD_CHUNK;++i) x=x*1664525u+1013904223u;
        __asm__ volatile(""::"r"(x));
        report=1;
    }
}
