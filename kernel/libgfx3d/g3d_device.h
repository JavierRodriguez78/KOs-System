/* The contract between libgfx3d and a 3D device backend (#44).
 *
 * Not installed for programs: they see <kos/gfx3d.h> only. A device driver
 * (virtio-gpu with VirGL first, #45-#51) offers a g3d_device_t; the library
 * asks it about itself, picks it or the CPU (g3d_select), and sends it the
 * same work the CPU renderer would do. kernel/docs/gfx3d.md#backends
 * explains the rules; tests/gfx3d/test_backend.c checks them with a
 * simulated device.
 *
 * What a device must do:
 * - query() never fails and never blocks for long: it reports how far the
 *   device got (g3d_device_stage), what it can do and its limits.
 * - Each call works on a target the library has already checked, and
 *   arguments the library has already validated (a bad call never reaches
 *   the device). Pixels follow <kos/gfx3d.h>'s rules (coverage, culling,
 *   depth, texture sampling); they need not be bit-identical to the CPU.
 * - When clear() or draw() returns, the program's colour buffer holds the
 *   result: the device writes it back before returning. Not so for a
 *   context opened with G3D_OPEN_DEVICE_PIXELS: its frames leave the device
 *   with present() only.
 * - The device keeps its own depth buffer; the program's is not touched.
 * - A call returns KOS_GFX_OK, KOS_GFX_E_DEVICE_LOST when the device no
 *   longer works (from then on every call on that handle returns it), or
 *   another negative code when that call failed and drew nothing.
 * - close() accepts any handle open() gave, lost or not, and never fails.
 *
 * Plain C, fixed-size integers, so it builds for KOs and for the host. */

#ifndef KOS_G3D_DEVICE_H
#define KOS_G3D_DEVICE_H

#include <kos/gfx3d.h>

#ifdef __cplusplus
extern "C" {
#endif

#define G3D_DEVICE_INTERFACE 1u     /* g3d_device_t.interface this library speaks */

/* How far a device got. Each stage includes the ones before it: only
   G3D_STAGE_READY_3D can draw. A device found on the PCI bus is not enough. */
enum g3d_device_stage {
    G3D_STAGE_ABSENT = 0,           /* nothing there */
    G3D_STAGE_FOUND,                /* detected (PCI), driver not started */
    G3D_STAGE_FAILED,               /* the driver started and failed (timeout, refused feature) */
    G3D_STAGE_DISPLAY_ONLY,         /* it works, but only displays: no 3D */
    G3D_STAGE_READY_3D,             /* a 3D context was created and answers */
};

/* open()'s flags. The second is sent only to a device with KOS_G3D_CAP_PRESENT */
#define G3D_OPEN_DEPTH          1u  /* with a depth buffer of the device's own */
#define G3D_OPEN_DEVICE_PIXELS  2u  /* the program does not look at its colour buffer (#52) */

typedef struct g3d_device_status {
    uint32_t stage;                 /* g3d_device_stage */
    uint32_t caps;                  /* KOS_G3D_CAP_* */
    uint32_t max_size;              /* largest target width and height it draws */
    char     name[32];              /* NUL-terminated, e.g. "virtio-gpu (virgl)" */
} g3d_device_status_t;

/* One draw call, validated. Either `indices` (index_count of them, each <
   vertex_count) or consecutive vertices (indices NULL, index_count 0). */
typedef struct g3d_device_draw {
    const kos_g3d_mat4_t*    mvp;   /* projection * view * model */
    uint32_t                 cull;  /* KOS_G3D_CULL_*, | G3D_DRAW_MODULATE */
    const kos_g3d_texture_t* texture;   /* NULL: vertex colours */
    const kos_g3d_vertex_t*  vertices;
    uint32_t                 vertex_count;
    const uint16_t*          indices;
    uint32_t                 index_count;
} g3d_device_draw_t;

/* In g3d_device_draw_t.cull: the texture is tinted by the vertex colours
   (KOS_G3D_TEXTURE_MODULATE). Sent only to a device with
   KOS_G3D_CAP_MODULATE; older programs never set it. */
#define G3D_DRAW_MODULATE 0x100u
#define G3D_DRAW_CULL     0xFFu

/* A program calls these in the kernel, through the pointer. */
typedef struct g3d_device {
    uint32_t interface;             /* G3D_DEVICE_INTERFACE */
    void     (*query)(g3d_device_status_t* out);
    /* A context drawing into `target` (checked, at most max_size) */
    int32_t  (*open)(const kos_g3d_target_t* target, uint32_t flags, uint32_t* handle);
    void     (*close)(uint32_t handle);
    int32_t  (*clear)(uint32_t handle, uint32_t flags, uint32_t color);
    int32_t  (*draw)(uint32_t handle, const g3d_device_draw_t* draw);
    /* Only with KOS_G3D_CAP_PRESENT (older devices end here). For contexts
       with G3D_OPEN_DEVICE_PIXELS: the window shows what was drawn since
       the last present(). What the target then holds is undefined. The
       codes of kos_gfx_present(), or KOS_GFX_E_DEVICE_LOST. */
    int32_t  (*present)(uint32_t handle, kos_gfx_window_t window);
} g3d_device_t;

/* The device the library asks, or NULL: none. It is the one set with
   g3d_set_device (the kernel's copy of the library; the tests, a simulated
   one), else g3d_system_device(). The library reads it at every init; a
   context keeps the device it opened. */
void g3d_set_device(const g3d_device_t* dev);
const g3d_device_t* g3d_get_device(void);
/* For a program: the kernel's device, from the system call table (#51). NULL
   when nothing replaces the library's own, as in the tests. */
const g3d_device_t* g3d_system_device(void);

/* The choice, from the mode and what the device reports. Pure: it calls
   nothing. `status` NULL means no device; `dev_interface` is the device's
   g3d_device_t.interface. Returns KOS_G3D_BACKEND_DEVICE, _CPU, or _NONE
   (hardware mode without a usable device) and sets *reason. */
uint32_t g3d_select(uint32_t mode, const g3d_device_status_t* status, uint32_t dev_interface,
                    const kos_g3d_target_t* target, uint32_t* reason);

#ifdef __cplusplus
}
#endif

#endif
