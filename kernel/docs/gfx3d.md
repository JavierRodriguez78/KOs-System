# 3D renderer for applications (`<kos/gfx3d.h>`)

Status: **API defined (#10); triangles are rasterized (#11)**. Transforms
and clipping (#12), the depth buffer (#13) and textures (#14) follow; a
textured cube demo (#15) validates it in QEMU. Until #12 the draw calls are
not available to programs. Tracking issue: #4.

A small software renderer that programs link with. It draws triangles into a
colour buffer the program owns and the program shows that buffer with
`kos_gfx_present()` from the [graphics API](gfx_api.md). It is not part of
the kernel or the compositor, and it uses no GPU: there is no OpenGL,
Vulkan, shader or 3D acceleration.

## Design choices

- **Fixed point, not float.** Every number is `kos_fx`, 16.16 fixed point
  (`KOS_FX_ONE` = 1.0). KOs does not save the x87 FPU state when it switches
  threads, so two programs using floating point at once could corrupt each
  other; `kcc` has no floating point either. Fixed point also gives
  bit-identical pixels everywhere, which lets the tests compare images
  exactly on the build machine and in QEMU. `KOS_FX(0.5)` converts a
  constant (folded by the compiler: no FPU instruction is emitted);
  `KOS_FX_INT(i)` and `KOS_FX_RATIO(n, d)` work on any integer.
- **The program owns all memory.** KOs programs have no allocator, so the
  context, the colour buffer, the depth buffer and the textures are the
  program's (static arrays or the stack). The library keeps pointers to
  them, never copies, and never allocates.
- **Plain C, no system calls.** The renderer only depends on `stdint.h`, so
  it builds for KOs and, unchanged, for the build machine, where its tests
  run without QEMU.

## Formats

- **Colour:** XRGB8888, one `uint32_t` per pixel, `0x00RRGGBB`, the same
  format `kos_gfx_present()` takes. The top byte is ignored on input and
  written as 0.
- **Target:** `kos_g3d_target_t` — pixels (4-byte aligned), width and height
  (1..`KOS_G3D_MAX_SIZE` = 1024) and stride in bytes (>= width × 4, a
  multiple of 4; rows may be padded). `kos_g3d_surface()` fills a
  `kos_gfx_surface_t` for it.
- **Depth:** one `uint32_t` per pixel, packed (width per row),
  `KOS_G3D_DEPTH_BYTES(w, h)` bytes. Values are private to the library;
  smaller is nearer. Optional: without a depth buffer triangles are painted
  in the order they are drawn.
- **Textures:** `kos_g3d_texture_t` — XRGB8888 texels, opaque, power-of-two
  width and height from 1 to `KOS_G3D_MAX_TEXTURE` (1024), stride in bytes.
  One sampling mode: nearest texel, perspective-correct, repeating outside
  0..1. No image loaders, transparency, bilinear filtering or mipmaps.
- **Vertices:** `kos_g3d_vertex_t` (24 bytes) — position `x, y, z` in model
  space, texture coordinates `u, v` (`KOS_FX_ONE` spans the texture once)
  and a `color` interpolated across untextured triangles. Textured triangles
  take the texel colour and ignore `color`.

## Coordinates

- **Model, world and view space:** right-handed, Y up; the camera looks down
  −Z (`kos_g3d_mat4_look_at` builds such a view).
- **Matrices:** `kos_g3d_mat4_t` is row-major (`m[row * 4 + col]`) and
  multiplies column vectors on the right: `p' = M × p`, so `A × B` applies
  `B` first. Each vertex is transformed by `projection × view × model`.
- **Angles:** `KOS_G3D_TURN` (65536) is a full turn; `KOS_G3D_DEG(d)`
  converts degrees. Rotations are counter-clockwise looking from the
  positive axis towards the origin.
- **Clip space:** after the projection a point is visible when
  `−w ≤ x ≤ w`, `−w ≤ y ≤ w` and `0 ≤ z ≤ w` (`z = 0` on the near plane,
  `z = w` on the far plane). `kos_g3d_mat4_perspective` builds such a
  matrix. Triangles are clipped against these planes **before** dividing by
  `w`, so a triangle crossing the near plane is cut, never divided by zero
  or a negative `w`.
- **Screen:** the viewport is the whole target. NDC `x = −1` is the left
  edge and `y = +1` the top edge; pixel `(px, py)` covers
  `[px, px+1) × [py, py+1)` with its centre at `(px + 0.5, py + 0.5)` and
  `py = 0` at the top.
- **Coverage:** a pixel is drawn when its centre is inside the triangle.
  Centres exactly on an edge follow the top-left rule, so triangles sharing
  an edge never draw a pixel twice or leave a gap. Triangles with zero area
  draw nothing.
- **Facing:** a triangle is front-facing when its corners appear
  counter-clockwise on screen. `KOS_G3D_CULL_BACK` (the default) skips the
  others; `KOS_G3D_CULL_NONE` draws both sides.
- **Depth:** interpolated as `z / w`, which is linear on screen for this
  projection; a pixel is written only when it is strictly nearer than what
  the depth buffer holds (at equal depth the first triangle drawn stays). Clearing depth resets every
  pixel to "farthest".
- **Range:** model coordinates should stay within ±32767 and the products
  of the matrices within the 16.16 range; larger values are not detected.

## Errors

Functions return `KOS_GFX_OK` (0) or a negative code from `<kos/gfx.h>`:

| Code | When |
|---|---|
| `KOS_GFX_E_INVALID` | null pointer, size or stride out of range, depth buffer too small, texture not a power of two, vertex count not a multiple of 3 or over `KOS_G3D_MAX_VERTICES`, index out of range, a context that was not initialised |
| `KOS_GFX_E_UNSUPPORTED` | unknown clear flag or cull mode |

A call that fails changes nothing: a bad draw call draws no triangle.

## Lifetime of resources

| Resource | Owner | Must stay valid |
|---|---|---|
| `kos_g3d_context_t` | program | from `kos_g3d_init` to `kos_g3d_destroy` |
| colour target and depth buffer | program | while the context is initialised |
| texture | program | while it is set with `kos_g3d_set_texture` |
| vertex and index arrays | program | only during the draw call |

`kos_g3d_destroy` forgets the pointers; since the library allocates nothing,
nothing leaks, and the context can be initialised again. The context's
fields are private: only its size is part of the header.

## Functions

| Function | Purpose |
|---|---|
| `kos_g3d_init(ctx, target, depth, depth_bytes)` | start drawing into a target, with or without depth |
| `kos_g3d_destroy(ctx)` | stop using the buffers |
| `kos_g3d_clear(ctx, flags, color)` | fill colour and/or reset depth |
| `kos_g3d_set_model/view/projection(ctx, m)` | the transforms |
| `kos_g3d_set_cull(ctx, mode)` | back-face culling |
| `kos_g3d_set_texture(ctx, tex)` | texture for the next triangles, or NULL |
| `kos_g3d_draw_triangles(ctx, v, count)` | triangles from consecutive vertices |
| `kos_g3d_draw_indexed(ctx, v, n, idx, count)` | triangles from an index list |
| `kos_g3d_surface(ctx, &surface)` | describe the target for `kos_gfx_present` |
| `kos_g3d_mat4_*`, `kos_g3d_sin/cos` | matrices and trigonometry in fixed point |

## Rasterizer

`kernel/libgfx3d/raster.c` draws one triangle given in screen coordinates
(24.8 fixed point: 8 bits of sub-pixel precision) into a colour buffer:

- Edge functions in 64-bit integers, evaluated at pixel centres and stepped
  one pixel at a time. A pixel is written when its centre is inside all
  three edges; a centre exactly on an edge counts for top and left edges
  only, so triangles sharing an edge cover each pixel on it exactly once.
- Either winding is drawn (culling is decided before, from the projected
  triangle). A triangle with zero area writes nothing.
- Only the triangle's bounding box clipped to the target is visited, so
  nothing is ever written outside the target or into row padding, however
  far the corners are.
- Colours are planes over the screen: their gradients are computed once per
  triangle (one 64-bit division each, done by `g3d_div64`, as programs are
  linked without libgcc) and added per pixel.

The library sources are in `kernel/libgfx3d/` (target `gfx3d`, built with
the applications' flags). `g3d_internal.h` is the internal interface the
tests use.

## Tests

The renderer is plain C, so its tests run on the build machine, without
QEMU or a window:

```sh
cmake --build ~/.cache/kos-system/build --target gfx3d_tests
G3D_TEST_PPM=/tmp/g3d cmake --build ~/.cache/kos-system/build --target gfx3d_tests   # also write the images
```

`kernel/tests/gfx3d/test_raster.c` compares the rasterizer pixel by pixel
with a reference written independently from the rules above (doubles, no
incremental stepping): coverage must match exactly and colours within one
level. It covers the inside of triangles with known pixel counts, shared
edges (a split quad, a fan of 24 triangles around an off-grid centre and
edges through pixel centres: every pixel drawn exactly once), triangles
outside the target, partly outside or huge (a canary frame and row padding
must stay untouched), zero-area triangles, both windings and the 64-bit
division. A fixed scene's hash guards against unnoticed changes. The target
first checks with `tests/gfx3d/check_no_libgcc.sh` that the i386 objects
need no libgcc or floating-point helpers.

The host build is 64-bit; a `lib/libc/stdint.h` shim in `tests/gfx3d/host`
maps the KOs header to the host's. Built for i386 the same scene gives the
same hash.

## Example

`kernel/tests/gfx3d_example.c` is a minimal program (a spinning coloured
triangle in a window). The build compiles it as target `gfx3d_example`
with the applications' flags and `-Werror`; it is linked into a program
once the renderer exists.

```c
static uint32_t color[320 * 200], depth[320 * 200];
static kos_g3d_context_t ctx;

kos_g3d_target_t target = { color, 320, 200, 320 * 4 };
kos_g3d_init(&ctx, &target, depth, sizeof depth);

kos_g3d_mat4_t proj, view;
kos_g3d_mat4_perspective(&proj, KOS_G3D_DEG(60), KOS_FX_RATIO(320, 200), KOS_FX(0.1), KOS_FX_INT(100));
kos_g3d_mat4_translate(&view, 0, 0, KOS_FX_INT(-3));
kos_g3d_set_projection(&ctx, &proj);
kos_g3d_set_view(&ctx, &view);

kos_g3d_clear(&ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, 0x101828);
kos_g3d_draw_triangles(&ctx, vertices, 3);

kos_gfx_surface_t surface;
kos_g3d_surface(&ctx, &surface);
kos_gfx_present(window, &surface);
```
