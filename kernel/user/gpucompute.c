#include "gfx_demo_runtime.h"
#include <kos/gpu_compute_command.h>
#include <kos/gpu.h>
static float reference[KOS_GPU_COMPUTE_SIDE_MAX],scratch[KOS_GPU_COMPUTE_SIDE_MAX];
static kos_gpu_compute_reply_t reply;
static int32_t call(uint32_t op,void* p,uint32_t n) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GPU_COMPUTE),
        (uint32_t)(uintptr_t)p,n,op);
}
int main(void) {
    uint16_t cs;__asm__ volatile("movw %%cs,%0":"=r"(cs));if((cs&3)!=3)return 2;
    const char* argv[9];int argc=kos_argc();
    kos_gpu_compute_request_t req={0};
    if(argc>=1&&argc<=9)for(int i=0;i<argc;++i)argv[i]=kos_argv(i);
    if(argc<1||argc>9||!kos_gpu_compute_parse(argc,argv,&req)) {
        kos_printf("gpucompute: usage [memory|posted|model|latency 0|1] [--size 8..64] [--layers 1..3] [--runs 1..4]\n");
        return 1;
    }
    kos_printf("gpucompute: Ring 3 mode=%u side=%u layers=%u runs=%u\n",req.mode,req.side,req.layers,req.runs);
    uint32_t cpu_us=0;
    if(req.mode!=KOS_GPU_COMPUTE_MODEL) {
        uint32_t start=kos_uptime_us();
        for(uint32_t i=0;i<req.runs;++i)kos_gpu_compute_cpu(&req,reference,scratch);
        cpu_us=(kos_uptime_us()-start)/req.runs;
    }
    int32_t r=call(KOS_GPU_COMPUTE_SUBMIT,&req,sizeof(req));
    if(r!=KOS_SC_OK){kos_printf("gpucompute: request denied (%d)\n",r);return 2;}
    uint32_t start=kos_uptime_ms();
    while((r=call(KOS_GPU_COMPUTE_POLL,&reply,sizeof(reply)))==KOS_SC_E_AGAIN) {
        if((uint32_t)(kos_uptime_ms()-start)>=15000u){kos_printf("gpucompute: timeout\n");return 2;}
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_SLEEP_TICKS),1,0,0);
    }
    if(r!=KOS_SC_OK||reply.size!=sizeof(reply)||reply.mode!=req.mode||!reply.closed){kos_printf("gpucompute: invalid result (%d)\n",r);return 2;}
    if(reply.status!=KOS_SC_OK){kos_printf("gpucompute: device failed (%d); no GPU result claimed\n",reply.status);return 2;}
    if(req.mode==KOS_GPU_COMPUTE_MODEL)cpu_us=reply.cpu_us;
    if(reply.backend==KOS_GPU_COMPUTE_CPU) {
        kos_printf("gpucompute: no usable 3D device; the CPU computes; cpu_us=%u\n",cpu_us);
        kos_printf("gpucompute: done backend=CPU closed=1 (Ring 3)\n");return 0;
    }
    if(reply.backend!=KOS_GPU_COMPUTE_VIRGL||reply.runs!=req.runs) return 2;
    int passed=1;
    if(req.mode!=KOS_GPU_COMPUTE_MODEL) {
        if(reply.count!=req.side)return 2;
        for(uint32_t i=0;i<req.side;++i) {
            union {float f;uint32_t u;} bits;bits.u=reply.output[i];
            float diff=bits.f-reference[i];if(diff<0)diff=-diff;
            if(!(diff<=0.0001f))passed=0;
        }
    } else if(reply.error_e9>100000u)passed=0;
    if(req.mode==KOS_GPU_COMPUTE_MEMORY&&reply.intact!=req.layers)passed=0;
    kos_printf("gpucompute: virtual GPU (%s) cpu_us=%u gpu_us=%u load_us=%u bytes=%u intact=%u max_step_us=%u\n",
       reply.host==KOS_GPU_HOST_SOFTWARE?"host software":"host renderer not physically verified",cpu_us,
       reply.gpu_us,reply.load_us,reply.bytes,reply.intact,reply.max_step_us);
    kos_printf("gpucompute: %s backend=VirGL closed=1 (Ring 3)\n",passed?"done":"WRONG");
    return passed?0:3;
}
