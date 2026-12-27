#ifndef KOS_CPUSTAT_COMMAND_H
#define KOS_CPUSTAT_COMMAND_H
#include <kos/cpu_sample.h>
#define KOS_CPUSTAT_SNAPSHOT 1u
#define KOS_CPUSTAT_STREAM   2u
#define KOS_CPUSTAT_RECORD   3u
#define KOS_CPUSTAT_SCHED    4u   /* scheduler counters per CPU (#320) */
typedef struct kos_cpustat_options {uint32_t mode,value;} kos_cpustat_options_t;
static inline int cpu_arg_equal(const char* a,const char* b) {
    while(*a&&*b&&*a==*b){++a;++b;}return *a==*b;
}
static inline int cpu_uint(const char* s,uint32_t max,uint32_t* out) {
    uint32_t n=0;if(!s||!*s)return 0;
    for(unsigned i=0;s[i];++i){
        if(i>=10||s[i]<'0'||s[i]>'9')return 0;
        uint32_t d=(uint32_t)(s[i]-'0');
        if(n>max/10u||(n==max/10u&&d>max%10u))return 0;
        n=n*10u+d;
    }
    *out=n;return 1;
}
static inline int kos_cpustat_parse(int argc,const char* const* argv,kos_cpustat_options_t* out) {
    out->mode=KOS_CPUSTAT_SNAPSHOT;out->value=5;
    if(argc==1)return 1;
    if(argc==2&&cpu_arg_equal(argv[1],"sched")){out->mode=KOS_CPUSTAT_SCHED;out->value=0;return 1;}
    if(argc==2)return cpu_uint(argv[1],KOS_CPU_SAMPLE_HISTORY,&out->value)&&out->value!=0;
    if(argc!=3)return 0;
    if(cpu_arg_equal(argv[1],"stream"))out->mode=KOS_CPUSTAT_STREAM;
    else if(cpu_arg_equal(argv[1],"record"))out->mode=KOS_CPUSTAT_RECORD;
    else return 0;
    return cpu_uint(argv[2],KOS_CPU_RECORD_MAX_S,&out->value)&&
        (out->mode==KOS_CPUSTAT_RECORD||out->value!=0);
}
#endif
