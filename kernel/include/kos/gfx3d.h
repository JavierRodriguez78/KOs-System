#ifndef KOS_GFX3D_H
#define KOS_GFX3D_H

/* KOs 3D renderer: a software (CPU) rasterizer linked into the program.
 *
 * It draws triangles into a colour buffer the program owns, in the same
 * XRGB8888 format <kos/gfx.h> presents; kos_g3d_surface() describes that
 * buffer for kos_gfx_present(). It runs in the program's thread (programs
 * built by kcc call the copy in the kernel image); nothing runs in the
 * compositor. No OpenGL, Vulkan or shaders. Version 2 lets a 3D device
 * (a GPU) draw instead, behind the same functions: see "Backends" below.
 *
 * Numbers are 16.16 fixed point (kos_fx), not float: kcc has no floating
 * point, and fixed point gives the same pixels on every machine (tests
 * compare them exactly).
 *
 * The library never allocates. The program provides the context, the colour
 * buffer, the depth buffer and the textures, and they must stay valid while
 * the context uses them. See kernel/docs/gfx3d.md for the full contract. */

#include <lib/libc/stdint.h>
#include <kos/gfx.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOS_G3D_VERSION 4u     /* 2: backends and their selection (kos_g3d_init_ex)
                                  3: frames shown by the device (kos_g3d_present)
                                  4: textures tinted by the vertex colours (kos_g3d_set_texture_mode) */

/* ---- Fixed point -------------------------------------------------------- */

typedef int32_t kos_fx;                       /* 16.16: 0x00010000 is 1.0 */

#define KOS_FX_SHIFT     16
#define KOS_FX_ONE       ((kos_fx)0x00010000)
#define KOS_FX_HALF      ((kos_fx)0x00008000)
#define KOS_FX_INT(i)    ((kos_fx)((int32_t)(i) * 65536))       /* integer -> fixed */
#define KOS_FX_RATIO(n, d) ((kos_fx)(((int32_t)(n) * 65536) / (int32_t)(d)))
/* Constant expressions only (folded by the compiler, no FPU at run time) */
#define KOS_FX(c)        ((kos_fx)((c) * 65536.0 + ((c) < 0 ? -0.5 : 0.5)))

/* Angles: a full turn is KOS_G3D_TURN (65536); 90 degrees is 16384. */
#define KOS_G3D_TURN     65536
#define KOS_G3D_DEG(d)   ((int32_t)((int32_t)(d) * 65536 / 360))

/* ---- Return codes (shared with <kos/gfx.h>) ----------------------------- */
/* KOS_GFX_OK, KOS_GFX_E_INVALID (bad argument or size),
   KOS_GFX_E_UNSUPPORTED (unknown flag or mode),
   KOS_GFX_E_UNAVAILABLE (KOS_G3D_MODE_HARDWARE and no usable 3D device),
   KOS_GFX_E_DEVICE_LOST (the 3D device stopped working; see below). */

/* ---- Limits ------------------------------------------------------------- */

#define KOS_G3D_MAX_SIZE      1024u    /* colour target width and height */
/* Bounded Ring 3 targets for the protected 3D service. Large windows use
   the existing maximized graphics ABI; these do not raise 2D window quotas. */
#define KOS_USER_G3D_MAX_WIDTH   640u
#define KOS_USER_G3D_MAX_HEIGHT  480u
#define KOS_G3D_MAX_TEXTURE   1024u    /* texture width and height */
#define KOS_G3D_MAX_VERTICES  65535u   /* vertices per draw call */

/* ---- Vectors and matrices ----------------------------------------------- */

typedef struct kos_g3d_vec3 { kos_fx x, y, z; } kos_g3d_vec3_t;

/* 4x4 matrix, row-major: m[row * 4 + col]. Vectors are columns and are
   multiplied on the right: p' = M * p. So A * B applies B first. */
typedef struct kos_g3d_mat4 { kos_fx m[16]; } kos_g3d_mat4_t;

void kos_g3d_mat4_identity(kos_g3d_mat4_t* out);
/* out = a * b (out may be a or b) */
void kos_g3d_mat4_mul(kos_g3d_mat4_t* out, const kos_g3d_mat4_t* a, const kos_g3d_mat4_t* b);
void kos_g3d_mat4_translate(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z);
void kos_g3d_mat4_scale(kos_g3d_mat4_t* out, kos_fx x, kos_fx y, kos_fx z);
/* Rotations by `angle` (KOS_G3D_TURN units), counter-clockwise looking from
   the positive axis towards the origin */
void kos_g3d_mat4_rotate_x(kos_g3d_mat4_t* out, int32_t angle);
void kos_g3d_mat4_rotate_y(kos_g3d_mat4_t* out, int32_t angle);
void kos_g3d_mat4_rotate_z(kos_g3d_mat4_t* out, int32_t angle);
/* Perspective projection. fov_y: vertical field of view in KOS_G3D_TURN
   units, KOS_G3D_DEG(1)..KOS_G3D_DEG(179); aspect: width / height > 0;
   0 < near < far. Returns KOS_GFX_E_INVALID (and leaves out untouched) for
   values outside those or a matrix whose terms do not fit kos_fx (an
   extreme aspect, or near and far too close for their size). */
int32_t kos_g3d_mat4_perspective(kos_g3d_mat4_t* out, int32_t fov_y, kos_fx aspect,
                                 kos_fx near_z, kos_fx far_z);
/* View matrix of a camera at `eye` looking at `target`, `up` roughly up.
   The identity when eye == target or up is zero or along the view. */
void kos_g3d_mat4_look_at(kos_g3d_mat4_t* out, const kos_g3d_vec3_t* eye,
                          const kos_g3d_vec3_t* target, const kos_g3d_vec3_t* up);

/* Sine and cosine of an angle in KOS_G3D_TURN units, as kos_fx */
kos_fx kos_g3d_sin(int32_t angle);
kos_fx kos_g3d_cos(int32_t angle);

/* ---- Geometry ----------------------------------------------------------- */

typedef struct kos_g3d_vertex {
    kos_fx   x, y, z;      /* position in model space */
    kos_fx   u, v;         /* texture coordinates: 0..KOS_FX_ONE spans the texture,
                              (0, 0) is the top-left corner of its first row */
    uint32_t color;        /* 0x00RRGGBB, interpolated across untextured triangles,
                              and across textured ones in KOS_G3D_TEXTURE_MODULATE */
} kos_g3d_vertex_t;

/* ---- Textures ----------------------------------------------------------- */

/* Opaque XRGB8888 texels the program owns (the top byte is ignored), first
   row at the top. Width and height are powers of two from 1 to
   KOS_G3D_MAX_TEXTURE. Sampling is nearest-texel, perspective correct, and
   repeats outside 0..1 (u = 1.25 samples like u = 0.25): the texel at u is
   floor(u * width) modulo width. */
typedef struct kos_g3d_texture {
    const uint32_t* pixels;
    uint32_t width, height;
    uint32_t stride;       /* bytes per row: >= width * 4, multiple of 4 */
} kos_g3d_texture_t;

/* ---- Context ------------------------------------------------------------ */

/* The colour buffer triangles are drawn into: the program's memory. */
typedef struct kos_g3d_target {
    uint32_t* pixels;      /* XRGB8888, top row first, 4-byte aligned */
    uint32_t  width;       /* 1..KOS_G3D_MAX_SIZE */
    uint32_t  height;      /* 1..KOS_G3D_MAX_SIZE */
    uint32_t  stride;      /* bytes per row: >= width * 4, multiple of 4 */
} kos_g3d_target_t;

/* Depth buffer: one uint32_t per target pixel, packed (width per row). */
#define KOS_G3D_DEPTH_BYTES(w, h) ((uint32_t)(w) * (uint32_t)(h) * 4u)

/* Back-face culling */
#define KOS_G3D_CULL_NONE   0u
#define KOS_G3D_CULL_BACK   1u     /* skip triangles seen from behind (default) */
#define KOS_G3D_CULL_FRONT  2u

/* Clear flags */
#define KOS_G3D_CLEAR_COLOR 0x1u
#define KOS_G3D_CLEAR_DEPTH 0x2u

/* The context: allocate it anywhere (static, stack). Its fields are private
   and may change between versions; only the size is fixed by this header. */
typedef struct kos_g3d_context {
    uint32_t magic;
    kos_g3d_target_t target;
    uint32_t* depth;
    uint32_t  cull;
    const kos_g3d_texture_t* texture;
    kos_g3d_mat4_t model, view, projection, mvp;
    uint32_t  mvp_dirty;
    uint32_t  stats_triangles;     /* triangles that reached the rasterizer */
    uint32_t  stats_pixels;        /* pixels they wrote */
    uint32_t  backend;             /* KOS_G3D_BACKEND_*: who draws (version 2) */
    uint32_t  selection;           /* mode | reason << 8 | flags << 16 */
    uint32_t  device_handle;       /* the device's context, while backend is DEVICE */
    const void* device;            /* the device that context belongs to */
    uint32_t  device_caps;
} kos_g3d_context_t;

/* ---- Backends (version 2) ------------------------------------------------

   Who draws: the CPU renderer of this library, or a 3D device (a GPU) behind
   the same functions. Either way the results land in the program's colour
   buffer, the same calls are accepted and rejected, and the program does
   not change. kos_g3d_init picks the backend in KOS_G3D_MODE_AUTO.

   A device is used only when it is ready to draw: its driver started, it
   created a 3D context, and it has every capability below. A device that
   was only detected (a PCI card), that only displays (2D) or that failed to
   start is never chosen. kernel/docs/gfx3d.md#backends has the full rules. */

/* How to choose (kos_g3d_options_t.mode) */
#define KOS_G3D_MODE_AUTO      0u  /* the device when it is ready, else the CPU (default) */
#define KOS_G3D_MODE_SOFTWARE  1u  /* the CPU, always: to compare or diagnose */
#define KOS_G3D_MODE_HARDWARE  2u  /* the device or nothing: init fails with
                                      KOS_GFX_E_UNAVAILABLE, never a silent CPU fallback */

/* Who draws (kos_g3d_backend_info_t.backend) */
#define KOS_G3D_BACKEND_NONE   0u  /* not initialised, or the init failed */
#define KOS_G3D_BACKEND_CPU    1u  /* this library, in the program's thread */
#define KOS_G3D_BACKEND_DEVICE 2u  /* a 3D device */

/* Why (kos_g3d_backend_info_t.reason); kos_g3d_reason_text() names them */
#define KOS_G3D_REASON_NONE             0u  /* not initialised */
#define KOS_G3D_REASON_DEVICE_READY     1u  /* a 3D device is ready: it draws */
#define KOS_G3D_REASON_SOFTWARE_MODE    2u  /* KOS_G3D_MODE_SOFTWARE asked for the CPU */
#define KOS_G3D_REASON_NO_DEVICE        3u  /* no 3D device in the system */
#define KOS_G3D_REASON_NOT_STARTED      4u  /* a device was found but its driver did not start */
#define KOS_G3D_REASON_DISPLAY_ONLY     5u  /* the device only displays (2D): no 3D */
#define KOS_G3D_REASON_MISSING_CAPS     6u  /* the device lacks a capability this API needs */
#define KOS_G3D_REASON_TARGET_TOO_LARGE 7u  /* the target is larger than the device draws */
#define KOS_G3D_REASON_OPEN_FAILED      8u  /* the device could not create a context for it */
#define KOS_G3D_REASON_DEVICE_LOST      9u  /* the device stopped working while in use */
#define KOS_G3D_REASON_INTERFACE        10u /* the device speaks an interface this library does not know */

/* What a device can do (kos_g3d_backend_info_t.device_caps). A device is
   chosen only with all of KOS_G3D_CAPS_REQUIRED: everything this API offers. */
#define KOS_G3D_CAP_TRIANGLES  0x01u  /* clipped, perspective-projected triangles, vertex colours */
#define KOS_G3D_CAP_DEPTH      0x02u  /* depth test and clear */
#define KOS_G3D_CAP_TEXTURES   0x04u  /* nearest, repeating, perspective-correct textures up to KOS_G3D_MAX_TEXTURE */
#define KOS_G3D_CAP_CULL       0x08u  /* back- and front-face culling */
#define KOS_G3D_CAPS_REQUIRED  0x0Fu
/* Not required: how the device's frames reach a window (version 3) */
#define KOS_G3D_CAP_PRESENT    0x10u  /* it shows them itself: KOS_G3D_FLAG_DEVICE_PIXELS works */
#define KOS_G3D_CAP_NO_COPY    0x20u  /* and without copying them to memory */
/* Not required: textures tinted by the vertex colours (version 4) */
#define KOS_G3D_CAP_MODULATE   0x40u  /* KOS_G3D_TEXTURE_MODULATE works */

/* kos_g3d_options_t.flags (version 3).
   DEVICE_PIXELS: the program neither reads nor writes its colour buffer. It
   draws with this library only, starts every frame with a clear of the
   colour (and of the depth, with one) and shows it with kos_g3d_present().
   A device then keeps the pixels to itself instead of copying them to the
   buffer after every draw. With the CPU nothing changes. The buffer must be
   given all the same: the CPU draws there if the device is lost. */
#define KOS_G3D_FLAG_DEVICE_PIXELS 0x1u

/* How frames reach the window (kos_g3d_backend_info_t.frames) */
#define KOS_G3D_FRAMES_MEMORY  0u  /* drawn in the colour buffer by the CPU */
#define KOS_G3D_FRAMES_COPIED  1u  /* drawn by the device, then copied to the colour buffer:
                                      right, but slow; for comparing and diagnosing, and
                                      where the desktop is not drawn by that device */
#define KOS_G3D_FRAMES_DEVICE  2u  /* drawn and shown by the device: never in memory */

typedef struct kos_g3d_options {
    uint32_t struct_size;   /* sizeof(kos_g3d_options_t) */
    uint32_t mode;          /* KOS_G3D_MODE_* */
    uint32_t flags;         /* KOS_G3D_FLAG_* */
} kos_g3d_options_t;

typedef struct kos_g3d_backend_info {
    uint32_t struct_size;   /* set by the caller: sizeof(kos_g3d_backend_info_t) */
    uint32_t backend;       /* KOS_G3D_BACKEND_* */
    uint32_t mode;          /* the mode asked for */
    uint32_t reason;        /* KOS_G3D_REASON_* */
    uint32_t device_caps;   /* KOS_G3D_CAP_* of the device looked at, 0 without one */
    char     device_name[32]; /* that device's name, NUL-terminated; "" without one */
    uint32_t frames;        /* KOS_G3D_FRAMES_* (version 3) */
} kos_g3d_backend_info_t;

/* Start a context drawing into `target`. `depth` is NULL (no depth test:
   triangles are painted in submission order) or a buffer of at least
   depth_bytes >= KOS_G3D_DEPTH_BYTES(width, height), which init clears.
   Matrices start as the identity, culling as KOS_G3D_CULL_BACK, no
   texture. Nothing is copied:
   target and depth must stay valid until kos_g3d_destroy. Returns
   KOS_GFX_E_INVALID for a null pointer, a size out of range, a bad stride
   or a depth buffer that is too small. */
int32_t kos_g3d_init(kos_g3d_context_t* ctx, const kos_g3d_target_t* target,
                     uint32_t* depth, uint32_t depth_bytes);

/* kos_g3d_init with a choice of backend. `options` NULL is
   KOS_G3D_MODE_AUTO (what kos_g3d_init does). `info`, when not NULL, gets
   the backend chosen and why, also when the call fails, so a program can
   say why KOS_G3D_MODE_HARDWARE was refused. Returns KOS_GFX_E_UNSUPPORTED
   for an unknown mode or flag, KOS_GFX_E_UNAVAILABLE in hardware mode
   without a usable device, else as kos_g3d_init. With the device, the
   program's depth buffer is not used (the device has its own) but must
   still be given, as the CPU takes over if the device is lost. */
int32_t kos_g3d_init_ex(kos_g3d_context_t* ctx, const kos_g3d_target_t* target,
                        uint32_t* depth, uint32_t depth_bytes,
                        const kos_g3d_options_t* options, kos_g3d_backend_info_t* info);

/* The backend a context uses and why. After a device loss in auto mode it
   says KOS_G3D_BACKEND_CPU, KOS_G3D_REASON_DEVICE_LOST. */
int32_t kos_g3d_backend_info(const kos_g3d_context_t* ctx, kos_g3d_backend_info_t* info);

/* A short English text for a KOS_G3D_REASON_* value ("no 3D device") */
const char* kos_g3d_reason_text(uint32_t reason);

/* Device loss. When the device stops working, the call that finds out
   draws nothing and returns KOS_GFX_E_DEVICE_LOST. Then:
   - KOS_G3D_MODE_AUTO: the context has moved to the CPU. The depth buffer
     was cleared; what the frame drew before stays in the colour buffer.
     Draw the frame again (from its kos_g3d_clear); it continues on the CPU.
   - KOS_G3D_MODE_HARDWARE: every later clear and draw returns
     KOS_GFX_E_DEVICE_LOST. Call kos_g3d_destroy; kos_g3d_init_ex can try
     again. Setting matrices, culling or the texture never fails for it. */

/* Forget the buffers and texture; the context can be initialised again.
   The library holds nothing else, so nothing leaks. */
void kos_g3d_destroy(kos_g3d_context_t* ctx);

/* Fill the colour buffer with `color` and/or reset the depth buffer to
   "farthest" (flags KOS_G3D_CLEAR_*). Clear depth once per frame. */
int32_t kos_g3d_clear(kos_g3d_context_t* ctx, uint32_t flags, uint32_t color);

/* Transforms applied to every vertex: projection * view * model */
int32_t kos_g3d_set_model(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
int32_t kos_g3d_set_view(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);
int32_t kos_g3d_set_projection(kos_g3d_context_t* ctx, const kos_g3d_mat4_t* m);

int32_t kos_g3d_set_cull(kos_g3d_context_t* ctx, uint32_t mode);

/* Texture for the next triangles, or NULL for vertex colours. Not copied.
   KOS_GFX_E_INVALID for a size that is not a power of two up to
   KOS_G3D_MAX_TEXTURE, a bad stride or null pixels. */
int32_t kos_g3d_set_texture(kos_g3d_context_t* ctx, const kos_g3d_texture_t* tex);

/* How a texture meets the vertex colours (version 4):
   - KOS_G3D_TEXTURE_REPLACE (the default): the texel as it is; the vertex
     colours are ignored.
   - KOS_G3D_TEXTURE_MODULATE: each channel of the texel times the vertex
     colour, interpolated across the triangle like an untextured one, over
     255: white (0xFFFFFF) leaves the texel as it is, 0x808080 halves it,
     black makes it black. For light and shade on textured surfaces.
   Untextured triangles are drawn the same in both. KOS_GFX_E_UNSUPPORTED
   for another mode, or on a 3D device without KOS_G3D_CAP_MODULATE (the
   mode is then unchanged; the CPU renderer always has it). */
#define KOS_G3D_TEXTURE_REPLACE  0u
#define KOS_G3D_TEXTURE_MODULATE 1u
int32_t kos_g3d_set_texture_mode(kos_g3d_context_t* ctx, uint32_t mode);

/* Draw count / 3 triangles from consecutive vertices (count a multiple of 3,
   at most KOS_G3D_MAX_VERTICES). */
int32_t kos_g3d_draw_triangles(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t count);

/* Draw index_count / 3 triangles whose corners are v[indices[i]]. Every
   index must be < vertex_count, or nothing is drawn (KOS_GFX_E_INVALID). */
int32_t kos_g3d_draw_indexed(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t vertex_count,
                             const uint16_t* indices, uint32_t index_count);

/* Describe the colour buffer for kos_gfx_present(). Not for a context with
   KOS_G3D_FLAG_DEVICE_PIXELS, whose buffer may be out of date. */
int32_t kos_g3d_surface(const kos_g3d_context_t* ctx, kos_gfx_surface_t* out);

/* Show the frame in a window of the target's size (version 3). It works with
   every context; with KOS_G3D_FLAG_DEVICE_PIXELS and a device whose frames
   the desktop can show (KOS_G3D_FRAMES_DEVICE) nothing is copied to memory.
   With that flag the colour and depth are undefined afterwards: clear both.
   Returns the codes of kos_gfx_present(), or KOS_GFX_E_DEVICE_LOST: then
   the frame was not shown; draw it again, as after a lost draw. */
int32_t kos_g3d_present(kos_g3d_context_t* ctx, kos_gfx_window_t window);

#ifdef __cplusplus
}
#endif

#endif /* KOS_GFX3D_H */
