#ifndef KOS_GPU_COMPUTE_COMMAND_H
#define KOS_GPU_COMPUTE_COMMAND_H
#include <lib/libc/stdint.h>
#include <kos/user_syscall.h>

/* Fixed-size, pointer-free diagnostic protocol; no physical/device addresses. */
#define KOS_GPU_COMPUTE_SIDE_MAX 64u
#define KOS_GPU_COMPUTE_LAYERS_MAX 3u
#define KOS_GPU_COMPUTE_RUNS_MAX 4u
#define KOS_GPU_COMPUTE_MATRIX 1u
#define KOS_GPU_COMPUTE_MEMORY 2u
#define KOS_GPU_COMPUTE_POSTED 3u
#define KOS_GPU_COMPUTE_MODEL 4u
#define KOS_GPU_COMPUTE_LATENCY 5u
#define KOS_GPU_COMPUTE_CPU 0u
#define KOS_GPU_COMPUTE_VIRGL 1u
#define KOS_GPU_COMPUTE_SUBMIT 1u
#define KOS_GPU_COMPUTE_POLL 2u

typedef struct kos_gpu_compute_request {
    uint32_t size, mode, side, layers, runs, seed;
} kos_gpu_compute_request_t;

typedef struct kos_gpu_compute_reply {
    uint32_t size, mode, backend, count, runs, load_us, gpu_us, cpu_us;
    uint32_t bytes, intact, error_e9, max_step_us, closed, host;
    int32_t status;
    uint32_t output[KOS_GPU_COMPUTE_SIDE_MAX];
} kos_gpu_compute_reply_t;

#ifdef __cplusplus
static_assert(sizeof(kos_gpu_compute_request_t)==24, "compute request ABI");
static_assert(sizeof(kos_gpu_compute_reply_t)==316, "compute reply ABI");
#else
_Static_assert(sizeof(kos_gpu_compute_request_t)==24, "compute request ABI");
_Static_assert(sizeof(kos_gpu_compute_reply_t)==316, "compute reply ABI");
#endif

static inline int kos_gpu_compute_valid(const kos_gpu_compute_request_t* r) {
    return r && r->size==sizeof(*r) && r->mode>=KOS_GPU_COMPUTE_MATRIX &&
      r->mode<=KOS_GPU_COMPUTE_LATENCY && r->side>=8 &&
      r->side<=KOS_GPU_COMPUTE_SIDE_MAX && !(r->side&3u) &&
      r->layers>=1 && r->layers<=KOS_GPU_COMPUTE_LAYERS_MAX &&
      r->runs>=1 && r->runs<=KOS_GPU_COMPUTE_RUNS_MAX &&
      (r->mode!=KOS_GPU_COMPUTE_MODEL || (r->side<=32 && r->layers==2));
}
static inline int kos_gpu_compute_equal(const char* a,const char* b) {
    if(!a||!b)return 0;
    while(*a&&*b)if(*a++!=*b++)return 0;
    return *a==*b;
}
static inline int kos_gpu_compute_number(const char* s,uint32_t max,uint32_t* out) {
    uint32_t n=0;if(!s||!*s)return 0;
    for(;*s;++s){if(*s<'0'||*s>'9'||n>max/10u||n*10u+(uint32_t)(*s-'0')>max)return 0;n=n*10u+(uint32_t)(*s-'0');}
    *out=n;return 1;
}
/* Canonical parser shared by verified launcher and app. The command has no
   files, raw weights, shader, pointer, arbitrary device or quota arguments. */
static inline int kos_gpu_compute_parse(int argc,const char* const* argv,kos_gpu_compute_request_t* r) {
    if(!r||!argv||argc<1||argc>9)return 0;
    r->size=sizeof(*r);r->mode=KOS_GPU_COMPUTE_MATRIX;r->side=32;r->layers=2;r->runs=3;r->seed=17;
    int at=1;
    if(at<argc) {
        const char* m=argv[at];
        if(kos_gpu_compute_equal(m,"memory")){r->mode=KOS_GPU_COMPUTE_MEMORY;++at;}
        else if(kos_gpu_compute_equal(m,"posted")){r->mode=KOS_GPU_COMPUTE_POSTED;++at;}
        else if(kos_gpu_compute_equal(m,"model")){r->mode=KOS_GPU_COMPUTE_MODEL;r->side=8;++at;}
        else if(kos_gpu_compute_equal(m,"latency")){
            r->mode=KOS_GPU_COMPUTE_LATENCY;++at;
            if(at>=argc || (!kos_gpu_compute_equal(argv[at],"0")&&!kos_gpu_compute_equal(argv[at],"1")))return 0;
            r->seed=17u+(uint32_t)(argv[at++][0]-'0');
        }
    }
    unsigned seen=0;
    while(at<argc) {
        uint32_t* dst=0,max=0;unsigned bit=0;
        if(kos_gpu_compute_equal(argv[at],"--size")){dst=&r->side;max=KOS_GPU_COMPUTE_SIDE_MAX;bit=1;}
        else if(kos_gpu_compute_equal(argv[at],"--layers")){dst=&r->layers;max=KOS_GPU_COMPUTE_LAYERS_MAX;bit=2;}
        else if(kos_gpu_compute_equal(argv[at],"--runs")){dst=&r->runs;max=KOS_GPU_COMPUTE_RUNS_MAX;bit=4;}
        if(!dst||(seen&bit)||++at>=argc||!kos_gpu_compute_number(argv[at++],max,dst))return 0;
        seen|=bit;
    }
    return kos_gpu_compute_valid(r);
}
static inline int kos_gpu_compute_matches(const kos_gpu_compute_request_t* a,const kos_gpu_compute_request_t* b) {
    return kos_gpu_compute_valid(a)&&kos_gpu_compute_valid(b)&&a->mode==b->mode&&
        a->side==b->side&&a->layers==b->layers&&a->runs==b->runs&&a->seed==b->seed;
}
/* Same synthetic, exactly representable inputs for the private CPU baseline
   and protected device job. No reading user/kernel model files. */
static inline float kos_gpu_compute_weight(uint32_t seed,uint32_t layer,uint32_t row,uint32_t col,uint32_t side) {
    uint32_t x=seed+layer*0x9e3779b9u+row*0x85ebca6bu+col*0xc2b2ae35u;
    x^=x>>16;x*=0x7feb352du;x^=x>>15;
    return (float)((int32_t)(x&15u)-7)/(8.0f*(float)side);
}
static inline float kos_gpu_compute_input(uint32_t seed,uint32_t i) {
    return (float)((seed+i*13u)&7u)/8.0f+0.125f;
}
static inline void kos_gpu_compute_cpu(const kos_gpu_compute_request_t* r,float* a,float* b) {
    for(uint32_t i=0;i<r->side;++i)a[i]=kos_gpu_compute_input(r->seed,i);
    float* src=a;float* dst=b;
    for(uint32_t layer=0;layer<r->layers;++layer) {
        for(uint32_t row=0;row<r->side;++row) {
            float sum=0;
            for(uint32_t col=0;col<r->side;++col)
                sum+=src[col]*kos_gpu_compute_weight(r->seed,layer,row,col,r->side);
            dst[row]=sum>0?sum:0;
        }
        float* tmp=src;src=dst;dst=tmp;
    }
    if(src!=a)for(uint32_t i=0;i<r->side;++i)a[i]=src[i];
}
#endif
