#ifndef KOS_SCHED_STATS_FORMAT_H
#define KOS_SCHED_STATS_FORMAT_H
#include <kos/sched_stats.h>
#include <kos/cpustat_format.h>

// `cpustat sched` (#320): one line for the system and one per detected CPU,
// key=value, cumulative counters as read. Bounded, no 64-bit division.
static inline void sched_u64(kos_cpu_line_t* l,uint32_t hi,uint32_t lo) {
    char back[20],text[21];unsigned i=0;
    do {   // (hi:lo) / 10 in 16-bit steps: every partial quotient fits
        const uint32_t rh=hi%10u;hi/=10u;
        const uint32_t mid=(rh<<16)|(lo>>16),qm=mid/10u,rm=mid%10u;
        const uint32_t low=(rm<<16)|(lo&0xffffu),ql=low/10u;
        back[i++]=(char)('0'+low%10u);
        lo=(qm<<16)|ql;
    } while((hi||lo)&&i<20);
    for(unsigned j=0;j<i;++j)text[j]=back[i-j-1];
    text[i]=0;cpu_cat(l,text);
}
static inline const char* sched_running_name(uint32_t r) {
    switch(r){
    case KOS_SCHED_RUN_IDLE:return "idle";
    case KOS_SCHED_RUN_PINNED_KERNEL:return "pinned-kernel";
    case KOS_SCHED_RUN_PINNED_PROGRAM:return "pinned-program";
    case KOS_SCHED_RUN_FREE_KERNEL:return "free-kernel";
    case KOS_SCHED_RUN_FREE_PROGRAM:return "free-program";
    default:return 0;
    }
}
static inline int kos_sched_stats_render(const kos_sched_stats_t* s,kos_cpu_emit_fn emit,void* ctx) {
    if(s->size!=sizeof(*s)||s->version!=KOS_SCHED_STATS_VERSION||!s->detected||
       s->detected>KOS_SCHED_STATS_SLOTS||!s->online||s->online>s->detected||
       (s->online_mask>>s->detected))return 0;
    kos_cpu_line_t l={{0},0,1};
    cpu_field(&l,"cpustat-sched: detected=",s->detected);
    cpu_field(&l," online=",s->online);
    cpu_field(&l," online_mask=",s->online_mask);
    cpu_field(&l," tick=",s->tick);
    cpu_cat(&l," tsc=");sched_u64(&l,s->tsc_hi,s->tsc_lo);
    cpu_field(&l," threads=",s->threads);
    cpu_field(&l," ready=",s->ready_now);
    cpu_field(&l," free_kernel=",s->free_kernel);
    cpu_field(&l," free_program=",s->free_program);
    if(!cpu_flush(&l,emit,ctx))return 0;
    for(uint32_t i=0;i<s->detected;++i){
        const kos_sched_core_t* c=&s->core[i];
        const int online=(s->online_mask>>i)&1u;
        if(online!=(c->state==KOS_SCHED_CPU_ONLINE))return 0;
        kos_cpu_line_t k={{0},0,1};
        cpu_field(&k,"cpustat-sched-core: cpu=",i);
        if(!online){cpu_cat(&k," state=detected");if(!cpu_flush(&k,emit,ctx))return 0;continue;}
        const char* running=sched_running_name(c->running);
        if(!running)return 0;
        cpu_cat(&k," state=online");
        cpu_field(&k," busy=",c->busy_ticks);
        cpu_field(&k," idle=",c->idle_ticks);
        cpu_cat(&k," halted=");sched_u64(&k,c->halted_hi,c->halted_lo);
        cpu_field(&k," switches=",c->switches);
        cpu_field(&k," runs=",c->runs);
        cpu_field(&k," migrations_in=",c->migrations_in);
        cpu_field(&k," samples=",c->ready_samples);
        cpu_field(&k," eligible=",c->ready_eligible);
        cpu_field(&k," ready_pinned=",c->ready_pinned);
        cpu_field(&k," stranded=",c->stranded);
        cpu_field(&k," wake_local=",c->wake_local);
        cpu_field(&k," wake_remote=",c->wake_remote);
        cpu_field(&k," ipi_sent=",c->ipi_sent);
        cpu_field(&k," ipi_received=",c->ipi_received);
        cpu_field(&k," affinity_moves=",c->affinity_moves);
        cpu_field(&k," handovers=",c->handovers);
        cpu_field(&k," placed=",c->placed);
        cpu_field(&k," pinned_kernel=",c->pinned_kernel);
        cpu_field(&k," pinned_program=",c->pinned_program);
        cpu_cat(&k," running=");cpu_cat(&k,running);
        if(!cpu_flush(&k,emit,ctx))return 0;
    }
    return 1;
}
#endif
