#ifndef KOS_CPUSTAT_FORMAT_H
#define KOS_CPUSTAT_FORMAT_H
#include <kos/cpu_sample.h>

// Shared formatter for the protected presentation and the low-overhead
// kernel-only serial measurement recorder. Each bounded line is emitted
// as one unit. No dynamic allocation, floating point or unbounded strings.
typedef int (*kos_cpu_emit_fn)(const char*, unsigned, void*);
typedef struct kos_cpu_line { char buf[512]; unsigned n; int ok; } kos_cpu_line_t;
static inline void cpu_cat(kos_cpu_line_t* l, const char* text) {
    while (*text) {
        if (l->n + 1 >= sizeof(l->buf)) { l->ok=0; return; }
        l->buf[l->n++]=*text++;
    }
}
static inline void cpu_num(kos_cpu_line_t* l,uint32_t n) {
    char back[10], text[11]; unsigned i=0;
    do { back[i++]=(char)('0'+n%10u); n/=10u; } while(n);
    for (unsigned j=0;j<i;++j) text[j]=back[i-j-1];
    text[i]=0;cpu_cat(l,text);
}
static inline void cpu_val(kos_cpu_line_t* l,uint32_t n) {
    if(n==KOS_CPU_SAMPLE_NONE) cpu_cat(l,"-"); else cpu_num(l,n);
}
static inline void cpu_pct(kos_cpu_line_t* l,uint32_t n) {
    if(n==KOS_CPU_SAMPLE_NONE) cpu_cat(l,"-");
    else {cpu_num(l,n/10);cpu_cat(l,".");cpu_num(l,n%10);}
}
static inline void cpu_field(kos_cpu_line_t* l,const char* key,uint32_t n) {
    cpu_cat(l,key);cpu_num(l,n);
}
static inline int cpu_flush(kos_cpu_line_t* l,kos_cpu_emit_fn emit,void* ctx) {
    cpu_cat(l,"\n");
    if(!l->ok) return 0;
    l->buf[l->n]=0;
    return emit(l->buf,l->n,ctx);
}
static inline int kos_cpustat_render(const kos_cpu_sample_t* s,int cores,kos_cpu_emit_fn emit,void* ctx) {
    if(s->size!=sizeof(*s)||s->version!=KOS_CPU_SAMPLE_VERSION||s->reserved||
       s->detected>KOS_CPU_SAMPLE_SLOTS||!s->seq||!s->history_count||
       s->history_count>KOS_CPU_SAMPLE_HISTORY||(s->valid_mask&~s->online_mask)||
       (s->online_mask>>s->detected)) return 0;
    unsigned online=0;
    for(unsigned i=0;i<s->detected;++i)if(s->online_mask&(1u<<i))++online;
    if(online!=s->cpus)return 0;
    kos_cpu_line_t l={{0},0,1};
    cpu_field(&l,"cpustat: seq=",s->seq);
    cpu_field(&l," window_us=",s->window_us);
    cpu_field(&l," complete=",s->complete);
    cpu_field(&l," cpus=",s->cpus);
    cpu_field(&l," ticks=",s->ticks);
    cpu_cat(&l," cpu_pct=");cpu_pct(&l,s->cpu_permille);
    cpu_field(&l," ready=",s->ready_tasks);
    cpu_field(&l," input=",s->input_events);
    cpu_cat(&l," p50_us=");cpu_val(&l,s->input_p50_us);
    cpu_cat(&l," p95_us=");cpu_val(&l,s->input_p95_us);
    cpu_cat(&l," max_us=");cpu_val(&l,s->input_max_us);
    cpu_field(&l," dropped=",s->input_dropped);
    cpu_field(&l," frames=",s->frames);
    cpu_cat(&l," frame_us=");cpu_val(&l,s->frame_us);
    cpu_field(&l," ram_free_kib=",s->ram_free_kib);
    cpu_field(&l," ram_total_kib=",s->ram_total_kib);
    cpu_field(&l," bg_ticks=",s->background_ticks);
    cpu_cat(&l," bg_pct=");cpu_pct(&l,s->background_permille);
    cpu_field(&l," bg_units=",s->background_units);
    cpu_cat(&l," quota=");if(s->quota_permille<0) cpu_cat(&l,"none");else cpu_pct(&l,(uint32_t)s->quota_permille);
    cpu_field(&l," cost_us=",s->cost_us);
    if(!cpu_flush(&l,emit,ctx)) return 0;
    if(!cores) return 1;
    for(unsigned i=0;i<s->detected;++i) {
        l.n=0;l.ok=1;
        cpu_field(&l,"cpustat-core: seq=",s->seq);cpu_field(&l," cpu=",i);
        if(!(s->online_mask&(1u<<i))) cpu_cat(&l," state=offline");
        else if(!(s->valid_mask&(1u<<i))) cpu_cat(&l," state=online sample=unavailable");
        else {
            const kos_cpu_core_sample_t* c=&s->core[i];
            cpu_cat(&l," state=online");
            cpu_field(&l," busy=",c->busy_ticks);cpu_field(&l," idle=",c->idle_ticks);
            cpu_field(&l," bg=",c->background_ticks);
            cpu_cat(&l," cpu_pct=");cpu_pct(&l,c->cpu_permille);
            cpu_cat(&l," bg_pct=");cpu_pct(&l,c->background_permille);
        }
        if(!cpu_flush(&l,emit,ctx)) return 0;
    }
    return 1;
}
#endif
