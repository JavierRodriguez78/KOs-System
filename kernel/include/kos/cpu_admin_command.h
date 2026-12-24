#ifndef KOS_CPU_ADMIN_COMMAND_H
#define KOS_CPU_ADMIN_COMMAND_H
#include <kos/cpustat_command.h>
// Kernel and verified user frontend share the bounded argument grammar.
#define KOS_CPU_ADMIN_LINE 1600u
#define KOS_CPU_ADMIN_PATH 96u
enum {
    CPU_ADMIN_NONE, CPU_QUOTA_STATUS, CPU_QUOTA_INVALID, CPU_QUOTA_ON, CPU_QUOTA_OFF,
    CPU_QUOTA_DELTA, CPU_QUOTA_SWEEP, CPU_ADAPT_STATUS, CPU_ADAPT_INVALID, CPU_ADAPT_LOG,
    CPU_ADAPT_ON, CPU_ADAPT_OFF, CPU_ADAPT_OBSERVE, CPU_ADAPT_RULE, CPU_ADAPT_MODEL,
    CPU_ADAPT_NONE, CPU_ADAPT_TEST, CPU_ADAPT_BAD, CPU_ADAPT_FILE, CPU_ADAPT_AUTO,
    CPU_ADAPT_CPU, CPU_ADAPT_GPU, CPU_ADAPT_FAULT, CPU_ADAPT_LEARN, CPU_ADAPT_TRAIN, CPU_ADAPT_TRAIN_STOP,
    CPU_ADAPT_PREVIOUS, CPU_ADAPT_SHADOW,
    CPU_ADMIN_LAST = CPU_ADAPT_SHADOW   /* the highest valid op: new ones go before this line */
};
typedef struct kos_cpu_admin_request {
    uint32_t op, seconds;
    int32_t delta;
    char path[KOS_CPU_ADMIN_PATH];
} kos_cpu_admin_request_t;
static inline int kos_cpu_admin_mutates(uint32_t op) {
    return (op>=CPU_QUOTA_ON&&op<=CPU_QUOTA_SWEEP)||op>=CPU_ADAPT_ON;
}
static inline uint32_t kos_cpu_admin_parse(int adapt,int argc,const char*const* argv,kos_cpu_admin_request_t* out) {
    out->op=adapt?CPU_ADAPT_INVALID:CPU_QUOTA_INVALID;
    out->seconds=0;out->delta=0;for(unsigned i=0;i<KOS_CPU_ADMIN_PATH;++i)out->path[i]=0;
    if(argc==1) return out->op=adapt?CPU_ADAPT_STATUS:CPU_QUOTA_STATUS;
    if(argc<2||argc>4)return out->op;
    const char* a=argv[1];
    if(!adapt) {
        if(argc==2&&cpu_arg_equal(a,"on"))return out->op=CPU_QUOTA_ON;
        if(argc==2&&cpu_arg_equal(a,"off"))return out->op=CPU_QUOTA_OFF;
        if(argc==3&&cpu_arg_equal(a,"sweep")) {
            if(cpu_uint(argv[2],30,&out->seconds)&&out->seconds>=6)return out->op=CPU_QUOTA_SWEEP;
            return out->op;
        }
        if(argc>3)return out->op;
        int sign=1;
        if(*a=='+'||*a=='-')sign=*a++=='-'?-1:1;
        uint32_t d=0;
        if(!cpu_uint(a,10,&d)||(d!=0&&d!=5&&d!=10))return out->op;
        out->seconds=10;
        if(argc==3&&(!cpu_uint(argv[2],60,&out->seconds)||!out->seconds))return out->op;
        out->delta=sign*(int32_t)d;
        return out->op=CPU_QUOTA_DELTA;
    }
    if(cpu_arg_equal(a,"log")&&argc<=3) {
        out->seconds=8;
        if(argc==3&&(!cpu_uint(argv[2],1000000,&out->seconds)||!out->seconds))return out->op;
        if(out->seconds>64)out->seconds=64;
        return out->op=CPU_ADAPT_LOG;
    }
    if(argc==2) {
        if(cpu_arg_equal(a,"on"))return out->op=CPU_ADAPT_ON;
        if(cpu_arg_equal(a,"off"))return out->op=CPU_ADAPT_OFF;
        if(cpu_arg_equal(a,"observe"))return out->op=CPU_ADAPT_OBSERVE;
        if(cpu_arg_equal(a,"learn"))return out->op=CPU_ADAPT_LEARN;
        if(cpu_arg_equal(a,"train"))return out->op=CPU_ADAPT_TRAIN;
        if(cpu_arg_equal(a,"shadow"))return out->op=CPU_ADAPT_SHADOW;
    }
    if(argc==3) {
        const char* b=argv[2];
        if(cpu_arg_equal(a,"active")) {
            if(cpu_arg_equal(b,"rule"))return out->op=CPU_ADAPT_RULE;
            if(cpu_arg_equal(b,"model"))return out->op=CPU_ADAPT_MODEL;
        }
        if(cpu_arg_equal(a,"model")) {
            if(cpu_arg_equal(b,"none"))return out->op=CPU_ADAPT_NONE;
            if(cpu_arg_equal(b,"test"))return out->op=CPU_ADAPT_TEST;
            if(cpu_arg_equal(b,"bad"))return out->op=CPU_ADAPT_BAD;
            if(cpu_arg_equal(b,"previous"))return out->op=CPU_ADAPT_PREVIOUS;
        }
        if(cpu_arg_equal(a,"run")) {
            if(cpu_arg_equal(b,"auto"))return out->op=CPU_ADAPT_AUTO;
            if(cpu_arg_equal(b,"cpu"))return out->op=CPU_ADAPT_CPU;
            if(cpu_arg_equal(b,"gpu"))return out->op=CPU_ADAPT_GPU;
        }
        if(cpu_arg_equal(a,"fault")&&cpu_arg_equal(b,"gpu"))return out->op=CPU_ADAPT_FAULT;
        if(cpu_arg_equal(a,"train")&&cpu_arg_equal(b,"stop"))return out->op=CPU_ADAPT_TRAIN_STOP;
    }
    if(argc==4&&cpu_arg_equal(a,"model")&&cpu_arg_equal(argv[2],"file")) {
        const char* p=argv[3];unsigned n=0;
        if(*p!='/'||!p[1])return out->op;
        while(p[n]&&n<KOS_CPU_ADMIN_PATH-1){out->path[n]=p[n];++n;}
        if(!p[n])return out->op=CPU_ADAPT_FILE;
    }
    return out->op;
}
#endif
