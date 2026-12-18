/* Internal interface of the 3D renderer library (libgfx3d).
 *
 * Not installed for programs: <kos/gfx3d.h> is the public API. The tests in
 * kernel/tests/gfx3d include this header to drive the rasterizer directly,
 * with screen coordinates, and compare the pixels it writes.
 *
 * Plain C on fixed-size integers only. No 64-bit division or modulo appears
 * anywhere (programs are linked without libgcc): g3d_div64 does it. */

#ifndef KOS_G3D_INTERNAL_H
#define KOS_G3D_INTERNAL_H

#include <kos/gfx3d.h>

#define G3D_MAGIC 0x4733444Bu          /* "G3DK": the context was initialised */

/* KOs' <lib/libc/stdint.h> has the types but not their limits */
#define G3D_I32_MAX ((int64_t)0x7FFFFFFF)
#define G3D_I32_MIN (-G3D_I32_MAX - 1)

/* Screen positions handed to the rasterizer are 24.8 fixed point: pixels
   with 8 bits of sub-pixel precision. Pixel (px, py) has its centre at
   (px * 256 + 128, py * 256 + 128). */
#define G3D_SUB_BITS  8
#define G3D_SUB_ONE   (1 << G3D_SUB_BITS)
#define G3D_SUB_HALF  (G3D_SUB_ONE / 2)

/* Attributes interpolated across a triangle, each 16.16 fixed point. */
enum {
    G3D_ATTR_R = 0,                     /* colour channels, 0..255 */
    G3D_ATTR_G,
    G3D_ATTR_B,
    G3D_NATTR
};

/* Depth: z / w of clip space, 0 on the near plane to G3D_DEPTH_ONE on the
   far plane. It is linear on screen, so it is interpolated like a colour,
   with G3D_DEPTH_FRAC extra bits in the per-pixel steps. The depth buffer
   is cleared to G3D_DEPTH_CLEAR, farther than any depth drawn. */
#define G3D_DEPTH_BITS  28
#define G3D_DEPTH_ONE   ((uint32_t)1 << G3D_DEPTH_BITS)
#define G3D_DEPTH_FRAC  6
#define G3D_DEPTH_CLEAR 0xFFFFFFFFu

/* Texturing, perspective-correct: u / w, v / w and 1 / w are linear on
   screen. Per polygon, 1 / w is scaled to q = 2^G3D_Q_BITS * w_min / w (so
   1 <= q <= 2^24) and the texture coordinates are moved by whole repeats
   to be positive, in texel units 16.16, below G3D_TEX_SPAN texels. Each
   pixel then divides (u * q) by q with a 64 / 32-bit division whose
   quotient fits 32 bits. */
#define G3D_Q_BITS   24

/* Textured spans: between pixels where the texel coordinates are exact, they
   are interpolated linearly as long as that moves the texture by at most
   2^-G3D_SPAN_ERR_SHIFT of a pixel, 1/8 (about: see raster.c). Far fewer
   divisions per pixel, and nothing visible. */
#ifndef G3D_SPAN_ERR_SHIFT
#define G3D_SPAN_ERR_SHIFT 3
#endif
#define G3D_TEX_SPAN 16384               /* texels a triangle may span (2^14) */

/* A triangle corner on screen */
typedef struct g3d_rvert {
    int32_t  x, y;                      /* 24.8 pixels */
    uint32_t z;                         /* depth, 0..G3D_DEPTH_ONE */
    int32_t  a[G3D_NATTR];              /* 16.16 */
    int32_t  w;                         /* clip-space w, 16.16, >= G3D_W_MIN */
    int32_t  u, v;                      /* texture coordinates as given, 16.16 */
    uint32_t q;                         /* prepared by g3d_prepare_texture: 1..2^24 */
    int32_t  tu, tv;                    /* texel units 16.16, 0..2^30 */
} g3d_rvert_t;

/* What the rasterizer draws into */
typedef struct g3d_raster_target {
    uint32_t* pixels;
    uint32_t  width, height;
    uint32_t  stride;                   /* bytes */
    uint32_t* depth;                    /* width * height values, or NULL: no depth test */
    const kos_g3d_texture_t* texture;   /* NULL: vertex colours; else corners need q, tu, tv */
    uint32_t  modulate;                 /* texels times the vertex colours (KOS_G3D_TEXTURE_MODULATE) */
} g3d_raster_target_t;

/* kos_g3d_context_t.cull holds the culling mode (KOS_G3D_CULL_*) in its low
   byte and G3D_STATE_MODULATE: the context keeps its size, which kcc
   programs fix. The device gets the same word in g3d_device_draw_t.cull. */
#define G3D_CULL_MASK      0xFFu          /* G3D_DRAW_CULL in g3d_device.h */
#define G3D_STATE_MODULATE 0x100u         /* G3D_DRAW_MODULATE */

/* Fill q, tu and tv of a projected polygon's corners for `tex` */
void g3d_prepare_texture(g3d_rvert_t* p, uint32_t n, const kos_g3d_texture_t* tex);

/* n / d for d != 0 when the quotient fits 32 bits ((n >> 32) < d): the
   i386 divl instruction, or C division elsewhere (same result) */
static inline uint32_t g3d_udiv64_32(uint64_t n, uint32_t d) {
#if defined(__kcc__)
    return __builtin_udiv64_32(n, d);
#elif defined(__i386__)
    uint32_t q, r;
    __asm__("divl %4" : "=a"(q), "=d"(r) : "a"((uint32_t)n), "d"((uint32_t)(n >> 32)), "rm"(d) : "cc");
    return q;
#else
    return (uint32_t)(n / d);
#endif
}

/* Fill the pixels whose centres lie inside the triangle (top-left rule on
   the edges), with the colour interpolated from its corners. With a depth
   buffer a pixel is written only when its interpolated depth is strictly
   less than the stored one, which it then replaces. Either winding is
   drawn. Writes stay inside the target. Returns the number of pixels
   written: 0 for a zero-area triangle, one outside the target or one
   hidden everywhere. */
uint32_t g3d_raster_triangle(const g3d_raster_target_t* t,
                             const g3d_rvert_t* v0, const g3d_rvert_t* v1, const g3d_rvert_t* v2);

/* ---- Geometry stage (draw.c) ---------------------------------------------

   A vertex in clip space: x, y, z, w in 16.16 (saturated to 32 bits) and
   its attributes. Visible when -w <= x <= w, -w <= y <= w, 0 <= z <= w. */
typedef struct g3d_cvert {
    int32_t x, y, z, w;
    int32_t a[G3D_NATTR];
    int32_t u, v;                       /* texture coordinates, 16.16 */
} g3d_cvert_t;

/* Smallest w kept by clipping (16.16): projection divides by w >= this */
#define G3D_W_MIN 16

/* A triangle clipped by the 7 planes (w >= G3D_W_MIN and the 6 of the view
   volume) has at most 3 + 7 corners */
#define G3D_MAX_POLY 10

/* Clip triangle (c0, c1, c2) to the view volume and project the polygon
   left onto a width x height screen. Returns its number of corners (0 when
   nothing is visible, else 3..G3D_MAX_POLY), written to out in order.
   Every corner satisfies 0 <= x <= width * 256 and 0 <= y <= height * 256
   (24.8): that is the domain the rasterizer receives. A new corner on an
   edge depends only on the edge's two ends, not on their order, so
   triangles sharing an edge are cut at the same point. */
uint32_t g3d_clip_project(const g3d_cvert_t* c0, const g3d_cvert_t* c1, const g3d_cvert_t* c2,
                          uint32_t width, uint32_t height, g3d_rvert_t out[G3D_MAX_POLY]);

/* v saturated to the int32 range */
int32_t g3d_sat32(int64_t v);

/* n / d rounded towards zero, without libgcc. d != 0. */
int64_t g3d_div64(int64_t n, int64_t d);

/* Shared by the library: checks a target description. */
int32_t g3d_check_target(const kos_g3d_target_t* t);

/* ---- Backends (context.c, backend.c) ----------------------------------- */

#if defined(__i386__)
/* Programs and the kernel's copy (for kcc programs) share this layout */
_Static_assert(sizeof(kos_g3d_context_t) == 320, "kos_g3d_context_t changed size");
#endif

/* kos_g3d_init's checks and set-up of the CPU state, no backend chosen.
   An initialised context's device is released first. */
int32_t g3d_init_cpu(kos_g3d_context_t* ctx, const kos_g3d_target_t* target,
                     uint32_t* depth, uint32_t depth_bytes);
/* The CPU's clear, flags already checked */
void g3d_clear_cpu(kos_g3d_context_t* ctx, uint32_t flags, uint32_t color);
/* Close the context's device context, if it has one */
void g3d_device_release(kos_g3d_context_t* ctx);
/* A device call's result. KOS_GFX_E_DEVICE_LOST releases the device and,
   in auto mode, moves the context to the CPU; it is returned as is. */
int32_t g3d_device_result(kos_g3d_context_t* ctx, int32_t rc);

#endif
