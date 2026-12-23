#include <kos/cpuload_command.h>
#include <assert.h>
#include <stdio.h>
int main(void) {
    kos_cpuload_options_t o;
    const char* good[]={"cpuload","16","3600","600","fg"};
    assert(kos_cpuload_parse(5,good,&o)&&o.workers==16&&o.seconds==3600&&o.burst==600&&!o.background);
    const char* fg[]={"cpuload","2","3","fg"}; assert(kos_cpuload_parse(4,fg,&o)&&!o.background&&!o.burst);
    const char* bg[]={"cpuload","1","1"}; assert(kos_cpuload_parse(3,bg,&o)&&o.background);
    const char* stop[]={"cpuload","stop"}; assert(kos_cpuload_parse(2,stop,&o)&&o.stop);
    const char* bad[]={"0","17","-1","1x","99999999999",""," 1","+1"};
    for (unsigned i=0;i<sizeof(bad)/sizeof(*bad);++i) { const char* argv[]={"cpuload",bad[i],"1"}; assert(!kos_cpuload_parse(3,argv,&o)); }
    const char* extra[]={"cpuload","1","2","fg","extra"}; assert(!kos_cpuload_parse(5,extra,&o));
    const char* longrun[]={"cpuload","1","3601"}; assert(!kos_cpuload_parse(3,longrun,&o));
    const char* longburst[]={"cpuload","1","1","601"}; assert(!kos_cpuload_parse(4,longburst,&o));
    assert(kos_cpuload_step(100,100,1000,200)==0);
    assert(kos_cpuload_step(300,100,1000,200)==200);
    assert(kos_cpuload_step(500,100,1000,200)==0);
    assert(kos_cpuload_step(350,100,300,200)==50);
    assert(kos_cpuload_step(400,100,300,200)==KOS_SC_E_TIMEOUT);
    assert(kos_cpuload_step(2,0xfffffff0u,20,0)==0);
    assert(kos_cpuload_step(4,0xfffffff0u,20,0)==KOS_SC_E_TIMEOUT);
    puts("CPU load command bounds, burst and wrap-safe deadline PASS");
}
