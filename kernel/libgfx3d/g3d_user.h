/* The 3D device for isolated (Ring 3) programs: what KOS_SC_G3D_* take
 * (kernel/docs/user_syscall_abi.md). user_device.c, compiled into the program
 * by kcc-user, makes the calls; the kernel (src/lib/user_gfx3d.cpp) checks
 * them again from scratch. Not installed: programs see <kos/gfx3d.h> only.
 *
 * Frames stay in the device (G3D_OPEN_DEVICE_PIXELS, always): a program that
 * looks at its pixels after each draw gets the CPU renderer. */
#ifndef KOS_G3D_USER_H
#define KOS_G3D_USER_H

#include <kos/gfx3d.h>

#define G3D_USER_CONTEXTS     2u        /* open at once in a program */
#define G3D_USER_MAX_CORNERS  24576u    /* triangle corners in one call: a longer draw is several */

typedef struct g3d_user_open {
    uint32_t struct_size;
    uint32_t flags;                     /* G3D_OPEN_DEPTH or 0 */
    kos_g3d_target_t target;            /* written only by a present that answers 1 */
    uint32_t handle;                    /* out */
} g3d_user_open_t;

typedef struct g3d_user_draw {
    uint32_t struct_size;
    uint32_t cull;                      /* KOS_G3D_CULL_* | G3D_DRAW_MODULATE */
    uint32_t textured;                  /* 1: texture is valid */
    kos_g3d_texture_t texture;
    const kos_g3d_vertex_t* vertices;
    uint32_t vertex_count;
    const uint16_t* indices;            /* or NULL with index_count 0 */
    uint32_t index_count;
    kos_g3d_mat4_t mvp;
} g3d_user_draw_t;

#endif
