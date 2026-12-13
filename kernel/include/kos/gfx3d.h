#ifndef KOS_GFX3D_H
#define KOS_GFX3D_H

/* KOs 3D renderer: a software (CPU) rasterizer linked into the program.
 *
 * It draws triangles into a colour buffer the program owns, in the same
 * XRGB8888 format <kos/gfx.h> presents; kos_g3d_surface() describes that
 * buffer for kos_gfx_present(). It runs in the program's thread (programs
 * built by kcc call the copy in the kernel image); nothing runs in the
 * compositor, and nothing uses the GPU: no OpenGL, Vulkan or shaders.
 *
 * Numbers are 16.16 fixed point (kos_fx), not float: KOs does not save the
 * x87 state between threads, kcc has no floating point, and fixed point
 * gives the same pixels on every machine (tests compare them exactly).
 *
 * The library never allocates. The program provides the context, the colour
 * buffer, the depth buffer and the textures, and they must stay valid while
 * the context uses them. See kernel/docs/gfx3d.md for the full contract. */

#include <lib/libc/stdint.h>
#include <kos/gfx.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOS_G3D_VERSION 1u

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
   KOS_GFX_E_UNSUPPORTED (unknown flag or mode). */

/* ---- Limits ------------------------------------------------------------- */

#define KOS_G3D_MAX_SIZE      1024u    /* colour target width and height */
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
    uint32_t color;        /* 0x00RRGGBB, interpolated across untextured triangles */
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
    uint32_t  reserved[5];
} kos_g3d_context_t;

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

/* Draw count / 3 triangles from consecutive vertices (count a multiple of 3,
   at most KOS_G3D_MAX_VERTICES). */
int32_t kos_g3d_draw_triangles(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t count);

/* Draw index_count / 3 triangles whose corners are v[indices[i]]. Every
   index must be < vertex_count, or nothing is drawn (KOS_GFX_E_INVALID). */
int32_t kos_g3d_draw_indexed(kos_g3d_context_t* ctx, const kos_g3d_vertex_t* v, uint32_t vertex_count,
                             const uint16_t* indices, uint32_t index_count);

/* Describe the colour buffer for kos_gfx_present(). */
int32_t kos_g3d_surface(const kos_g3d_context_t* ctx, kos_gfx_surface_t* out);

#ifdef __cplusplus
}
#endif

#endif /* KOS_GFX3D_H */
