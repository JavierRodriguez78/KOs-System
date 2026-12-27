#include <kos/cpustat_command.h>
#include <kos/cpustat_format.h>
#include <kos/sched_stats_format.h>
#include <kos/user_process_monitor.h>

static kos_cpu_sample_t sample;
static kos_sched_stats_t sched;
static int32_t call(uint32_t op,uint32_t a,uint32_t b,uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,op),a,b,c);
}
static int send_line(const char* text,unsigned n,void* context) {
    (void)context;
    while(n) {
        unsigned size=n>KOS_SC_MAX_WRITE?KOS_SC_MAX_WRITE:n;
        unsigned tries=0;
        for(;;) {
            int32_t r=call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)text,size);
            if(r==(int32_t)size)break;
            if(r!=KOS_SC_E_AGAIN||++tries>200||
               call(KOS_SC_SLEEP_TICKS,1,0,0)!=KOS_SC_OK)return 0;
        }
        text+=size;n-=size;
    }
    return 1;
}
static int message(const char* text,int code) {
    unsigned n=0;while(text[n])++n;return send_line(text,n,0)?code:2;
}
static int read_sample(uint32_t seq) {
    return kos_user_cpu_sample(&sample,seq);
}
static int render(void) {
    return kos_cpustat_render(&sample,1,send_line,0);
}
int main(int argc,char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if((cs&3)!=3)return 2;
    kos_cpustat_options_t opt;
    if(!kos_cpustat_parse(argc,(const char*const*)argv,&opt))
        return message("Usage: cpustat [1..64|stream 1..3600|record 0..3600|sched]\n",1);
    if(opt.mode==KOS_CPUSTAT_RECORD) {
        if(call(KOS_SC_CPU_RECORD,opt.value,0,0)!=KOS_SC_OK)
            return message("cpustat: recorder denied (root foreground required)\n",3);
        kos_cpu_line_t l={{0},0,1};
        cpu_field(&l,"cpustat-stream: ",opt.value);cpu_cat(&l," s");
        return cpu_flush(&l,send_line,0)?0:2;
    }
    if(opt.mode==KOS_CPUSTAT_SCHED) {
        if(kos_user_sched_stats(&sched)!=KOS_SC_OK||!kos_sched_stats_render(&sched,send_line,0))
            return message("cpustat: scheduler counters unavailable\n",3);
        return 0;
    }
    int32_t result=read_sample(0);
    if(result!=KOS_SC_OK && result!=KOS_SC_E_AGAIN)
        return message("cpustat: snapshot unavailable\n",3);
    if(opt.mode==KOS_CPUSTAT_SNAPSHOT) {
        if(result==KOS_SC_E_AGAIN)return message("cpustat: no samples yet (one a second after boot)\n",0);
        const uint32_t latest=sample.seq;
        uint32_t count=opt.value<sample.history_count?opt.value:sample.history_count;
        for(uint32_t i=0;i<count;++i) {
            uint32_t seq=latest-count+1+i;
            if(!seq||read_sample(seq)!=KOS_SC_OK)
                return message("cpustat: sample expired; retry\n",3);
            if(!render())return 2;
        }
        return 0;
    }
    uint32_t last=result==KOS_SC_OK?sample.seq:0;
    int32_t start=call(KOS_SC_UPTIME,0,0,0);
    if(start<0)return message("cpustat: clock unavailable\n",3);
    if(message("cpustat: live stream (Ctrl+C to stop)\n",0)!=0)return 2;
    if(result==KOS_SC_OK&&!render())return 2;
    // Use elapsed monotonic time rather than accumulating rendering overhead
    // on every one-second scheduler sleep. Uptime wraps at 2^31 milliseconds.
    const uint32_t duration=opt.value*1000u;
    for(;;) {
        int32_t now=call(KOS_SC_UPTIME,0,0,0);
        if(now<0)return message("cpustat: clock unavailable\n",3);
        uint32_t elapsed=((uint32_t)now-(uint32_t)start)&0x7fffffffu;
        if(elapsed>=duration)break;
        uint32_t ticks=(duration-elapsed+9u)/10u;
        if(ticks>KOS_USER_SLEEP_MAX)ticks=KOS_USER_SLEEP_MAX;
        if(call(KOS_SC_SLEEP_TICKS,ticks,0,0)!=KOS_SC_OK)
            return message("cpustat: scheduler unavailable\n",3);
        result=read_sample(0);
        if(result==KOS_SC_E_AGAIN)continue;
        if(result!=KOS_SC_OK)return message("cpustat: snapshot unavailable\n",3);
        uint32_t newest=sample.seq, available=sample.history_count;
        if(newest==last)continue;
        uint32_t count=last&&newest>last?newest-last:1;
        if(count>available)count=available;
        for(uint32_t n=0;n<count;++n) {
            uint32_t seq=newest-count+1+n;
            if(!seq||read_sample(seq)!=KOS_SC_OK)continue;
            if(!render())return 2;
        }
        last=newest;
    }
    return message("cpustat: stream complete\n",0);
}
