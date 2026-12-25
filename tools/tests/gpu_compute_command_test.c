#include <kos/gpu_compute_command.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if(!(x)){fprintf(stderr,"gpucompute command FAIL at %d\n",__LINE__);return 1;} }while(0)
int main(void) {
    kos_gpu_compute_request_t a,b;
    const char* basic[]={"gpucompute"};
    CHECK(kos_gpu_compute_parse(1,basic,&a));CHECK(a.side==32&&a.layers==2&&a.runs==3);
    const char* posted[]={"gpucompute","posted","--size","64","--layers","3","--runs","4"};
    CHECK(kos_gpu_compute_parse(8,posted,&b));CHECK(b.side==64&&b.layers==3&&b.runs==4&&b.mode==KOS_GPU_COMPUTE_POSTED);
    CHECK(!kos_gpu_compute_matches(&a,&b));CHECK(kos_gpu_compute_matches(&a,&a));
    const char* invalid[][4]={{"gpucompute","--size","0"},{"gpucompute","--size","65"},{"gpucompute","--size","4294967296"},
       {"gpucompute","--size","8x"},{"gpucompute","--layers","4"},{"gpucompute","--runs","5"},
       {"gpucompute","--runs","-1"},{"gpucompute","--size","9"},{"gpucompute","latency","2"},
       {"gpucompute","model","--size","64"},{"gpucompute","bogus","x"},{"gpucompute","--size",""}};
    for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);++i)CHECK(!kos_gpu_compute_parse(invalid[i][3]?4:3,invalid[i],&b));
    const char* dup[]={"gpucompute","--size","8","--size","16"};
    CHECK(!kos_gpu_compute_parse(5,dup,&b));
    const char* model[]={"gpucompute","model","--runs","1"};
    CHECK(kos_gpu_compute_parse(4,model,&b));CHECK(b.side==8&&b.mode==KOS_GPU_COMPUTE_MODEL);
    const char* latency[]={"gpucompute","latency","1"};
    CHECK(kos_gpu_compute_parse(3,latency,&b));CHECK(b.seed==18&&b.mode==KOS_GPU_COMPUTE_LATENCY);
    const char* all_latency[]={"gpucompute","latency","1","--size","64","--layers","3","--runs","4"};
    CHECK(kos_gpu_compute_parse(9,all_latency,&b));CHECK(b.side==64&&b.layers==3&&b.runs==4);
    float v[64],w[64],v2[64],w2[64];
    kos_gpu_compute_cpu(&a,v,w);kos_gpu_compute_cpu(&a,v2,w2);
    CHECK(!memcmp(v,v2,a.side*sizeof(float)));
    for(unsigned i=0;i<a.side;++i)CHECK(v[i]>=0&&v[i]<=1);
    a.size=0;CHECK(!kos_gpu_compute_valid(&a));
    puts("GPU compute command: PASS (bounded scalar recipe, exact matching, deterministic CPU)");
    return 0;
}
