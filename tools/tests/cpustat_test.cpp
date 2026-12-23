#include <kos/cpustat_command.h>
#include <kos/cpustat_format.h>
#include <lib/cpu_sample_snapshot.hpp>
#include <cassert>
#include <cstdio>
#include <cstring>
static char output[4096];
static unsigned used;
static int capture(const char* line,unsigned n,void*) {
    assert(n<512 && used+n<sizeof(output));
    memcpy(output+used,line,n);used+=n;output[used]=0;return 1;
}
int main(){
    kos::process::telemetry::Sample s{};
    s.seq=10;s.window_us=1000000;s.cpus=2;s.detected=4;s.online_mask=9;s.valid_mask=1;
    s.ticks=100;s.cpu_permille=250;s.core[0]={25,75,5,250,50};
    s.quota_permille=1000;s.ram_total_kib=1000;s.ram_free_kib=900;
    const auto pub=kos::lib::MakeCpuSample(s,10);
    assert(pub.size==440&&pub.history_count==10&&pub.version==1&&pub.seq==10);
    assert(pub.core[3].cpu_permille==KOS_CPU_SAMPLE_NONE&&!pub.core[3].busy_ticks);
    assert(kos_cpustat_render(&pub,1,capture,nullptr));
    assert(strstr(output,"cpustat: seq=10 window_us=1000000 complete=0 cpus=2 ticks=100 cpu_pct=25.0"));
    assert(strstr(output,"quota=100.0 cost_us="));
    assert(strstr(output,"cpustat-core: seq=10 cpu=0 state=online busy=25 idle=75 bg=5 cpu_pct=25.0 bg_pct=5.0"));
    assert(strstr(output,"cpu=1 state=offline")&&strstr(output,"cpu=2 state=offline"));
    assert(strstr(output,"cpu=3 state=online sample=unavailable"));
    auto bad=pub;bad.valid_mask=2;assert(!kos_cpustat_render(&bad,1,capture,nullptr));
    bad=pub;bad.cpus=3;assert(!kos_cpustat_render(&bad,1,capture,nullptr));
    kos_cpustat_options_t opt;
    const char* a[]={"cpustat"};assert(kos_cpustat_parse(1,a,&opt)&&opt.mode==KOS_CPUSTAT_SNAPSHOT&&opt.value==5);
    const char* b[]={"cpustat","64"};assert(kos_cpustat_parse(2,b,&opt)&&opt.value==64);
    const char* c[]={"cpustat","stream","1"};assert(kos_cpustat_parse(3,c,&opt)&&opt.mode==KOS_CPUSTAT_STREAM);
    const char* d[]={"cpustat","record","0"};assert(kos_cpustat_parse(3,d,&opt)&&opt.mode==KOS_CPUSTAT_RECORD);
    const char* e[]={"cpustat","stream","0"};assert(!kos_cpustat_parse(3,e,&opt));
    const char* f[]={"cpustat","65"};assert(!kos_cpustat_parse(2,f,&opt));
    const char* g[]={"cpustat","record","3601"};assert(!kos_cpustat_parse(3,g,&opt));
    uint32_t n=77;assert(!cpu_uint("42949672960",3600,&n)&&n==77);assert(!cpu_uint("1x",64,&n));
    puts("CPU snapshot ABI, topology/status rendering, command bounds: PASS");
}
