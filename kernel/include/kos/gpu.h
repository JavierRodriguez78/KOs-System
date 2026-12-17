#ifndef KOS_GPU_H
#define KOS_GPU_H

/* What KOs knows about its 3D device, for hardware listings (lshw). Today
 * that is a virtio-gpu with VirGL (kernel/docs/virtio_gpu.md). It is
 * information only: to draw, use <kos/gfx3d.h>.
 *
 * Fields are only ever appended; struct_size says which ones the caller has. */

#include <lib/libc/stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOS_GPU_NONE         0u   /* no such device */
#define KOS_GPU_NOT_STARTED  1u   /* found, but it did not start: see reason */
#define KOS_GPU_NO_3D        2u   /* it answers, but without usable 3D: see reason */
#define KOS_GPU_READY_3D     3u   /* 3D works: it drew the boot triangle */

/* What the host says draws for a virtual GPU. The guest cannot check it */
#define KOS_GPU_HOST_UNKNOWN   0u
#define KOS_GPU_HOST_SOFTWARE  1u   /* the host's CPU (llvmpipe...) */
#define KOS_GPU_HOST_REPORTED  2u   /* another name: possibly a physical GPU */

#define KOS_GPU_MEMORY_UNKNOWN 0xFFFFFFFFu  /* the host does not say */

typedef struct kos_gpu_info {
    uint32_t struct_size;       /* in: sizeof(kos_gpu_info_t) */
    uint32_t state;             /* KOS_GPU_* */
    uint32_t bus, device, function;
    uint32_t vendor_id, device_id;
    uint32_t host;              /* KOS_GPU_HOST_* */
    uint32_t glsl;              /* e.g. 460; 0 without 3D */
    uint32_t max_texture;       /* side in pixels; 0 when not reported */
    uint32_t contexts;          /* 3D contexts open now */
    uint32_t resources;         /* buffers and textures alive, and their memory */
    uint32_t resource_kib;
    uint32_t draws;             /* draw commands since boot */
    char     renderer[64];      /* the host's renderer, "" when not reported */
    char     reason[64];        /* why there is no 3D, "" when there is */
    /* Appended later: zero from a kernel without them */
    uint32_t memory_total_kib;  /* the host card's memory, or KOS_GPU_MEMORY_UNKNOWN */
    uint32_t memory_free_kib;   /* what the host says KOs could still use, or the same; at most 2 s old */
    uint32_t busy_us;           /* time spent in 3D commands since boot; wraps around */
} kos_gpu_info_t;

/* 0, or -1: bad argument, or a kernel without this call. */
int32_t kos_gpu_info(kos_gpu_info_t* out);

#ifdef __cplusplus
}
#endif

#endif
