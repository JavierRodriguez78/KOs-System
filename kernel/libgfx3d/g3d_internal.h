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

/* A triangle corner on screen */
typedef struct g3d_rvert {
    int32_t x, y;                       /* 24.8 pixels */
    int32_t a[G3D_NATTR];               /* 16.16 */
} g3d_rvert_t;

/* What the rasterizer draws into */
typedef struct g3d_raster_target {
    uint32_t* pixels;
    uint32_t  width, height;
    uint32_t  stride;                   /* bytes */
} g3d_raster_target_t;

/* Fill the pixels whose centres lie inside the triangle (top-left rule on
   the edges), with the colour interpolated from its corners. Either
   winding is drawn. Writes stay inside the target. Returns the number of
   pixels written: 0 for a zero-area triangle or one outside the target. */
uint32_t g3d_raster_triangle(const g3d_raster_target_t* t,
                             const g3d_rvert_t* v0, const g3d_rvert_t* v1, const g3d_rvert_t* v2);

/* n / d rounded towards zero, without libgcc. d != 0. */
int64_t g3d_div64(int64_t n, int64_t d);

/* Shared by the library: checks a target description. */
int32_t g3d_check_target(const kos_g3d_target_t* t);

#endif
