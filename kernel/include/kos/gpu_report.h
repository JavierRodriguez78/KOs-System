#ifndef KOS_GPU_REPORT_H
#define KOS_GPU_REPORT_H
#include <kos/gpu.h>
// Bounded, pointer-free snapshot. Full legacy diagnostic lines, copied by
// the kernel launcher in thread context; no device operations in a syscall.
#define KOS_GPU_DETAILS_CAP 3500u
#define KOS_GPU_REPORT_BYTES 3704u
typedef struct kos_gpu_report {
    kos_gpu_info_t info;
    uint32_t length, truncated;
    char details[KOS_GPU_DETAILS_CAP];
} kos_gpu_report_t;
#ifdef __cplusplus
static_assert(sizeof(kos_gpu_report_t)==KOS_GPU_REPORT_BYTES, "GPU report ABI size");
#else
_Static_assert(sizeof(kos_gpu_report_t)==KOS_GPU_REPORT_BYTES, "GPU report ABI size");
#endif
static inline const char* kos_gpu_state_name(uint32_t state) {
    switch(state) {
        case KOS_GPU_NONE:return "absent";
        case KOS_GPU_NOT_STARTED:return "not-started";
        case KOS_GPU_NO_3D:return "display-only-or-failed";
        case KOS_GPU_READY_3D:return "ready-3d";
        default:return "unknown";
    }
}
static inline void kos_gpu_report_append(kos_gpu_report_t* r,const char* line) {
    unsigned n=r->length;
    if(r->truncated || n>=KOS_GPU_DETAILS_CAP-1){r->truncated=1;return;}
    unsigned i=0;
    for(;line[i] && n+2<KOS_GPU_DETAILS_CAP;++i) {
        unsigned char c=(unsigned char)line[i];
        r->details[n++]=(c>=32&&c<=126)?(char)c:'?';
    }
    if(line[i])r->truncated=1;
    if(n+1<KOS_GPU_DETAILS_CAP)r->details[n++]='\n';
    r->details[n]=0;r->length=n;
}
#endif
