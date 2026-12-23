#include <kos/gpu_report.h>
#include <kos/gputri_command.h>
#include <assert.h>
#include <stdio.h>
#define CHECK(expected,...) do{const char* args[]={__VA_ARGS__};assert(kos_gputri_parse(sizeof(args)/sizeof(*args),args,&g)==(expected));}while(0)
int main(void){
    kos_gpu_report_t report={0};
    assert(sizeof(report)==3704 && sizeof(report)<=4096);
    kos_gpu_report_append(&report,"device\033[31m");
    assert(report.details[6]=='?'&&report.details[11]=='\n'&&report.details[12]==0);
    for(unsigned i=0;i<500;++i)kos_gpu_report_append(&report,"bounded renderer report");
    assert(report.truncated&&report.length<KOS_GPU_DETAILS_CAP&&report.details[report.length]==0);
    assert(kos_gpu_state_name(KOS_GPU_READY_3D)[0]=='r');
    kos_gputri_args_t g;
    CHECK(1,"gputri");assert(g.mode==KOS_G3D_MODE_AUTO&&g.seconds==0);
    CHECK(1,"gputri","--hardware","--seconds","60");assert(g.mode==KOS_G3D_MODE_HARDWARE&&g.seconds==60);
    CHECK(1,"gputri","--seconds","1","--software");assert(g.mode==KOS_G3D_MODE_SOFTWARE&&g.seconds==1);
    CHECK(0,"gputri","--hardware","--software");
    CHECK(0,"gputri","--seconds","0");
    CHECK(0,"gputri","--seconds","61");
    CHECK(0,"gputri","--seconds","42949672960000");
    CHECK(0,"gputri","--seconds");
    CHECK(0,"gputri","--seconds","1","--seconds","2");
    CHECK(0,"gputri","--unknown");
    puts("GPU report bounds, renderer state and triangle options PASS");
}
