# 3D renderer for applications (`<kos/gfx3d.h>`)

Status: **API defined (#10); triangles are rasterized (#11); geometry is
transformed, clipped and projected (#12); depth buffer (#13); UV textures
(#14); validated in QEMU by the `cube3d` demo (#15)**: programs can draw
opaque meshes, coloured or textured, with a camera, perspective and hidden
surfaces removed. Tracking issue: #4. **Backends (#44, #51):** in QEMU with
VirGL the [virtio-gpu](virtio_gpu.md) draws, behind the same API; without it,
the CPU (see "Backends"). GPU tracking issue: #43.

A small software renderer that programs link with. It draws triangles into a
colour buffer the program owns and the program shows that buffer with
`kos_gfx_present()` from the [graphics API](gfx_api.md). It always runs in
the calling program's thread, on the program's memory: it is not part of
the compositor. Since version 2 a 3D device can take its place behind the
same API (see "Backends"). There is no OpenGL, Vulkan or shader for programs.
Programs built with gcc link their own copy; programs
compiled by kcc use the copy built into the kernel image (see below).

## Design choices

- **Fixed point, not float.** Every number is `kos_fx`, 16.16 fixed point
  (`KOS_FX_ONE` = 1.0). `kcc` has no floating point, and the library is
  also built into the kernel for kcc programs. Fixed point also gives
  bit-identical pixels everywhere, which lets the tests compare images
  exactly on the build machine and in QEMU. (When the renderer was written
  KOs did not save the x87 FPU state between threads; it has since #84, see
  [processes](processes.md#floating-point).) `KOS_FX(0.5)` converts a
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
  `KOS_G3D_DEPTH_BYTES(w, h)` bytes, 4-byte aligned. Values are private to
  the library; smaller is nearer. Optional: without a depth buffer
  triangles are painted in the order they are drawn.
- **Textures:** `kos_g3d_texture_t` — XRGB8888 texels (top byte ignored),
  opaque, first row at the top, power-of-two width and height from 1 to
  `KOS_G3D_MAX_TEXTURE` (1024), stride in bytes (rows may be padded). One
  sampling mode, fixed: nearest texel, perspective-correct, repeating
  outside 0..1 — the texel at `u` is `floor(u × width) mod width`, so
  `(u, v) = (0, 0)` is the top-left corner of the first texel and `u = 1`
  wraps to the first column again. No image loaders, transparency, bilinear
  filtering or mipmaps.
- **Vertices:** `kos_g3d_vertex_t` (24 bytes) — position `x, y, z` in model
  space, texture coordinates `u, v` (`KOS_FX_ONE` spans the texture once)
  and a `color` interpolated across untextured triangles. Textured triangles
  take the texel colour and ignore `color`, unless the texture mode is
  `KOS_G3D_TEXTURE_MODULATE` (version 4): then the texel is multiplied by it.

## Coordinates

- **Model, world and view space:** right-handed, Y up; the camera looks down
  −Z (`kos_g3d_mat4_look_at` builds such a view).
- **Matrices:** `kos_g3d_mat4_t` is row-major (`m[row * 4 + col]`) and
  multiplies column vectors on the right: `p' = M × p`, so `A × B` applies
  `B` first. Each vertex is transformed by `projection × view × model`.
- **Angles:** `KOS_G3D_TURN` (65536) is a full turn; `KOS_G3D_DEG(d)`
  converts degrees. Rotations are counter-clockwise looking from the
  positive axis towards the origin. `kos_g3d_mat4_perspective` takes a
  vertical field of view from 1 to 179 degrees.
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
  of the matrices within the 16.16 range. Larger values are saturated, not
  detected: the picture is then wrong, but nothing is written outside the
  target.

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
| `kos_g3d_set_texture_mode(ctx, mode)` | the texel as it is, or tinted by the vertex colours (version 4) |
| `kos_g3d_draw_triangles(ctx, v, count)` | triangles from consecutive vertices |
| `kos_g3d_draw_indexed(ctx, v, n, idx, count)` | triangles from an index list |
| `kos_g3d_surface(ctx, &surface)` | describe the target for `kos_gfx_present` |
| `kos_g3d_init_ex(ctx, target, depth, bytes, &options, &info)` | `init` with a choice of backend (version 2) |
| `kos_g3d_backend_info(ctx, &info)` | who draws and why |
| `kos_g3d_present(ctx, window)` | show the frame, from wherever it is (version 3) |
| `kos_g3d_reason_text(reason)` | that reason in words |
| `kos_g3d_mat4_*`, `kos_g3d_sin/cos` | matrices and trigonometry in fixed point |

## Backends

Since version 2 (#44) the same API can be served by two backends:

- the **CPU** renderer described in this document;
- a **3D device**: a GPU. Today that is virtio-gpu with VirGL in QEMU
  (#45–#52).

Whichever draws, the program calls the same functions and gets the same
validation and errors. Unless it [asks otherwise](#frames-that-stay-in-the-device),
the results land in its colour buffer, which it presents as before. Programs
written for version 1 keep working unchanged.

### Frames that stay in the device

Copying every picture from the device to the colour buffer, and from there to
the screen, costs more than drawing it. A program that does not look at its
pixels says so (version 3, #52):

```c
kos_g3d_options_t o = { sizeof o, KOS_G3D_MODE_AUTO, KOS_G3D_FLAG_DEVICE_PIXELS };
kos_g3d_init_ex(&ctx, &target, depth, sizeof depth, &o, &info);
/* each frame */
kos_g3d_clear(&ctx, KOS_G3D_CLEAR_COLOR | KOS_G3D_CLEAR_DEPTH, color);
kos_g3d_draw_triangles(&ctx, v, n);
kos_g3d_present(&ctx, window);          /* not kos_gfx_present */
```

It promises to:

- draw with this library only, never in the colour buffer by hand;
- clear colour and depth at the start of every frame;
- show the frame with `kos_g3d_present`, and draw it again if that returns
  `KOS_GFX_E_DEVICE_LOST`.

The colour buffer must still be given: the CPU draws there without a device,
or after losing it. `info.frames` says which way the frames go:

| `frames` | Meaning |
|---|---|
| `KOS_G3D_FRAMES_MEMORY` | the CPU draws them in the colour buffer |
| `KOS_G3D_FRAMES_COPIED` | the device draws them and they are copied to the colour buffer. A diagnostic route: once a frame with the flag, after every draw without it |
| `KOS_G3D_FRAMES_DEVICE` | the device draws and shows them: never in memory |

The last one needs the [desktop drawn by that same
device](virtio_gpu.md#the-desktop-on-the-device). `kos_g3d_present` works
with every context, so the same program runs in all three.

### Modes

`kos_g3d_init` uses `KOS_G3D_MODE_AUTO`. `kos_g3d_init_ex` takes the mode in
`kos_g3d_options_t`:

| Mode | Who draws |
|---|---|
| `KOS_G3D_MODE_AUTO` (default) | the device if it is usable, else the CPU |
| `KOS_G3D_MODE_SOFTWARE` | the CPU always; the device is not even asked (to compare and diagnose) |
| `KOS_G3D_MODE_HARDWARE` | the device or nothing: without a usable one `init_ex` returns `KOS_GFX_E_UNAVAILABLE` and the context stays uninitialised. It never falls back to the CPU silently |

### When a device is usable

Finding a card is not enough. A device is used only when all of these hold:

1. **Its driver reached the last stage** (`G3D_STAGE_READY_3D`) and created a
   3D context that answers. The stages before it all mean "no":
   - absent;
   - found on the PCI bus but not started;
   - failed while starting;
   - display only (2D, a framebuffer).
2. **It has every capability the API offers** (`KOS_G3D_CAPS_REQUIRED`):
   - triangles with clipping and perspective;
   - the depth test;
   - textures;
   - culling.

   A device with part of them is not used: a program may ask for any of them
   at any time.
3. **The target fits** the device's largest size.
4. **It speaks this library's interface version** (`G3D_DEVICE_INTERFACE`).
5. **It created a context for this target** (`open` succeeded).

`kos_g3d_init_ex` fills a `kos_g3d_backend_info_t` with the outcome, also
when it fails. `kos_g3d_backend_info` gives it later. Its fields:

| Field | Meaning |
|---|---|
| `backend` | `CPU`, `DEVICE`, or `NONE` (failed) |
| `mode` | the mode asked for |
| `reason` | why (below) |
| `device_caps`, `device_name` | the device looked at, if any |

| Reason | Text (`kos_g3d_reason_text`) | Auto mode | Hardware mode |
|---|---|---|---|
| `DEVICE_READY` | 3D device ready | device | device |
| `SOFTWARE_MODE` | software mode requested | CPU (software mode) | — |
| `NO_DEVICE` | no 3D device | CPU | error |
| `NOT_STARTED` | 3D device found but not started | CPU | error |
| `DISPLAY_ONLY` | device only displays (no 3D) | CPU | error |
| `MISSING_CAPS` | 3D device lacks a required feature | CPU | error |
| `TARGET_TOO_LARGE` | target larger than the 3D device allows | CPU | error |
| `OPEN_FAILED` | 3D device could not create a context | CPU | error |
| `INTERFACE` | 3D device interface not supported | CPU | error |
| `DEVICE_LOST` | 3D device lost | CPU, after a loss | every call fails |

`cube3d` prints it, e.g. `cube3d: renderer CPU (auto: no 3D device)`. Its
window title ends in `CPU` or `GPU`. `cube3d --software` and
`cube3d --hardware` force a mode. What it says in each QEMU profile:

| QEMU | `cube3d` | `cube3d --hardware` |
|---|---|---|
| `-device virtio-gpu-gl-pci` | `renderer 3D device (auto: 3D device ready), device virtio-gpu (virgl)` | the same, `hardware` |
| `-device virtio-gpu-pci` (2D) | `renderer CPU (auto: device only displays (no 3D)), device virtio-gpu` | `no renderer (hardware mode): device only displays (no 3D), device virtio-gpu` |
| `-vga std` or `-vga vmware` alone | `renderer CPU (auto: no 3D device)` | `no renderer (hardware mode): no 3D device` |

A ready device is used even if it is slower than the CPU (see
"Measurements"): auto mode looks at what works, not at speed.

### Losing the device

A device can stop working while in use: a reset, a timeout, a removed card.
The device reports it on the call that finds out. That call draws nothing
and returns `KOS_GFX_E_DEVICE_LOST`. Then:

- **Auto mode:**
  - The context has moved to the CPU and closed the device's context.
  - The CPU depth buffer is cleared. What the frame drew before the loss
    stays in the colour buffer.
  - The program should draw the frame again from its `kos_g3d_clear`.
    `cube3d` does that and prints `3D device lost, the CPU draws from now on`.
  - A program that ignores the error gets one incomplete frame, then
    correct frames.
- **Hardware mode:**
  - Every later clear and draw returns `KOS_GFX_E_DEVICE_LOST`. No CPU
    fallback, no pixels written.
  - `kos_g3d_backend_info` says `DEVICE`, `DEVICE_LOST`.
  - The program calls `kos_g3d_destroy`. It may then try `kos_g3d_init_ex`
    again, which fails while the device is still gone.

In both modes, setting matrices, culling or the texture never fails for a
loss: that state is the library's and is sent with every draw.

### Device contract

`kernel/libgfx3d/g3d_device.h` is the internal interface a driver
implements (`g3d_device_t`). It is not public: programs only see
`<kos/gfx3d.h>`.

- **`query`** reports the stage, the capabilities, the largest target and
  a name. It never fails.
- **`open` / `close`:** `open` creates a context for a target, with a depth
  buffer of the device's own when the program gave one. `close` accepts any
  handle `open` gave, lost or not.
- **`clear` and `draw`** receive only calls the library has already
  validated, so the device never sees an invalid one. A draw carries:
  - the combined matrix (projection × view × model);
  - the culling mode and the texture, and in the same word as the culling,
    `G3D_DRAW_MODULATE` for a tinted texture (sent only to a device with
    `KOS_G3D_CAP_MODULATE`; programs built before version 4 never set it);
  - the vertices and, for indexed draws, the indices.
- **Results:**
  - The colour buffer holds the result when `clear` or `draw` returns: the
    device writes it back. Not so for a context opened with
    `G3D_OPEN_DEVICE_PIXELS`, whose frames leave with `present`.
  - Pixels follow this document's rules: coverage, culling, depth and
    sampling. They need not be bit-identical to the CPU's.
  - The program's depth buffer is not used while the device draws. It must
    still be given, because the CPU takes over after a loss.
- **`present`** (only with `KOS_G3D_CAP_PRESENT`) shows what was drawn since
  the last one in a window. With `KOS_G3D_CAP_NO_COPY` too, without copying
  it to memory.
- **Return values:**
  - `KOS_GFX_OK`;
  - `KOS_GFX_E_DEVICE_LOST`: the device stopped working, and every later call
    on that handle returns it too;
  - any other negative code: that call failed and drew nothing.

**Where the device comes from.** The library asks `g3d_get_device()` at each
init.

- **An isolated (Ring 3) program's copy**, which kcc-user compiles, gets
  `user_device.c`: the same contract made of the
  [`G3D_*` system calls](user_syscall_abi.md#dispositivo-3d). It only opens
  contexts with `KOS_G3D_FLAG_DEVICE_PIXELS`. A program without the flag
  looks at its buffer after each draw, so the CPU draws for it
  (`OPEN_FAILED`).
- **The kernel's copy** (kcc programs use it) has the device set at boot.
- **A program's own copy** gets it from the kernel: `g3d_system_device()` in
  its system call stubs reads a pointer from the call table. The library has
  a weak version that answers "none", for the host tests.
- A program built before #51 has a library that does not ask: it keeps
  drawing with the CPU until it is built again.

### virtio-gpu as the device

`src/drivers/gpu/gfx3d_device.cpp` implements the contract on
[`Scene3d`](virtio_gpu.md#depth-and-textures).

| virtio-gpu | Stage told |
|---|---|
| not on the PCI bus | `ABSENT` |
| did not start, or stopped answering | `FAILED` |
| does not offer VIRGL | `DISPLAY_ONLY` |
| a boot check failed (context, resources, triangle, scene) | `FAILED` |
| the [boot scene](virtio_gpu.md#the-check-and-its-tolerance) was right | `READY_3D`, with every capability |

- **The program's buffer stays the truth.** A clear fills it. Before a draw it
  is compared with the last result, and rows the program changed are sent to
  the device; after it, the result is copied back. So a program can paint a
  background or a frame by hand, as with the CPU. With
  `KOS_G3D_FLAG_DEVICE_PIXELS` none of this is done.
- **Any failure is a loss.** If the device refuses a command or there is no
  memory for a texture, that context is finished and the call returns
  `KOS_GFX_E_DEVICE_LOST`: auto mode goes on with the CPU instead of showing
  half a picture. The kernel log has the cause (`gfx3d: draw failed, ...`).
  Other contexts are not affected, unless the device itself is gone.
- **At most 8 contexts at once.** The next program gets `OPEN_FAILED`: the CPU
  in auto mode.
- **Contexts belong to a program.** Its handles mean nothing to another one.
  They are freed when it ends, also without `kos_g3d_destroy`, and by the
  window manager when its thread is killed.
- **The log** says at boot what programs will use (`gfx3d: programs draw
  with: ...`), and each context opened.

**Context layout.** The context's size (320 bytes on i386) did not change.
Five reserved words now hold the backend, the mode and reason, and the
device's handle, pointer and capabilities.

## Rasterizer

`kernel/libgfx3d/raster.c` draws one triangle given in screen coordinates
(24.8 fixed point: 8 bits of sub-pixel precision) into a colour buffer:

- Edge functions in 64-bit integers, evaluated at pixel centres. A pixel is
  written when its centre is inside all three edges; a centre exactly on an
  edge counts for top and left edges only, so triangles sharing an edge
  cover each pixel on it exactly once.
- Rows are drawn as spans: for each row, the pixels where every edge
  function is non-negative are worked out with one division per edge that
  crosses the row, and only those are visited. They are exactly the pixels
  a test of each pixel would take (the image tests did not change).
- Either winding is drawn (culling is decided before, from the projected
  triangle). A triangle with zero area writes nothing.
- Spans are clipped to the triangle's bounding box clipped to the target, so
  nothing is ever written outside the target or into row padding, however
  far the corners are.
- Colours are planes over the screen: their gradients are computed once per
  triangle (one 64-bit division each, done by `g3d_div64`, as programs are
  linked without libgcc) and added per pixel. A textured triangle takes its
  colours from the texture, so it skips these planes.
- `g3d_div64` is exact (rounded towards zero, like C). On i386, when the
  divisor fits 32 bits (nearly always) it is two `divl` instructions; a
  larger divisor leaves a quotient under 2^32, found in 32 rounds. Until
  [ceniza](ceniza.md) it went bit by bit through 64 rounds: a triangle needs
  about 14 divisions, and its setup now costs a fraction of what it did.
  The results did not change: checked against the old version on 20
  million pairs, and the image tests pass unchanged.

What each change gave, measured with `ceniza --bench` at 320x240 on the CPU
(QEMU TCG, 4 CPUs, about 770 quads a frame):

| | gfx3d per frame | frames per second |
|---|---|---|
| Before (pixel tests over the bounding box, bit-by-bit division, two divisions per textured pixel) | 57 ms | 15 |
| `divl` for `g3d_div64`, no colour planes on textured triangles | 29 ms | 30 |
| Spans per row, perspective in stretches of up to 16 pixels | 17.5 ms | 46 |

At 640x480 the same frame now takes 35 ms of gfx3d (23 frames a second).

The library sources are in `kernel/libgfx3d/` (target `gfx3d`, built with
the applications' flags). `g3d_internal.h` is the internal interface the
tests use.

## Geometry stage

`kernel/libgfx3d/draw.c` takes each triangle of a draw call through:

1. **Transform:** each vertex by `projection × view × model` (recomputed
   only when a matrix changes), in 64-bit products saturated to 16.16:
   clip-space `x, y, z, w`.
2. **Clip, before dividing by `w`:** a triangle with all corners outside
   one plane is dropped; one crossing planes is cut by Sutherland–Hodgman
   against `w ≥ G3D_W_MIN` (16/65536, a guard for projections other than
   the perspective one) and the six planes of the view volume. A new corner
   is interpolated from the corner inside the plane, so an edge shared by
   two triangles is cut at the same point whichever way it is walked, and
   it is then put exactly on the plane. Colours are interpolated with it.
   At most 10 corners are left.
3. **Project:** `x_screen = (x / w + 1) × width / 2` and
   `y_screen = (1 − y / w) × height / 2`, in 24.8. After clipping `w` is
   positive and `|x|, |y| ≤ w`, so no division is by zero or by a negative
   number, and the results are clamped to the **agreed domain of clipped
   vertices: `0 ≤ x ≤ width × 256` and `0 ≤ y ≤ height × 256`**. That is
   all the rasterizer receives.
4. **Cull:** by the sign of the projected polygon's area (counter-clockwise
   as seen is front-facing).
5. **Rasterize:** the polygon as a fan of triangles. They share edges, so
   the top-left rule draws every pixel of the polygon once.

`stats_triangles` and `stats_pixels` in the context count the triangles
rasterized and the pixels written since `kos_g3d_init`.

The maths (`math.c`) is integer too: sine and cosine from a 257-entry
quarter-wave table with linear interpolation (within 1/65536 of the exact
value), matrix products in 64 bits, `look_at` normalising with an integer
square root.

## Depth buffer

The program provides the buffer (`KOS_G3D_DEPTH_BYTES(width, height)`
bytes, the library never allocates) to `kos_g3d_init`, which rejects one
that is too small or misaligned (`KOS_GFX_E_INVALID`) and clears it, so
the first frame draws even if the memory held garbage.
`kos_g3d_clear(ctx, KOS_G3D_CLEAR_DEPTH, …)` resets it to "farthest" and
must be called once per frame, with the colour; clearing only the colour
keeps the previous frame's depths and hides what is behind them.
`kos_g3d_destroy` forgets the pointer: later calls fail and never touch
the buffer again, which the program can reuse or release.

- **Values:** `z / w` of clip space, 28 bits: 0 on the near plane,
  `2^28` on the far plane. The cleared value (`0xFFFFFFFF`) is farther than
  anything drawn. For the perspective projection `z / w` is linear on
  screen, so it is computed at each corner after clipping and interpolated
  as a plane, with 6 extra fractional bits in the per-pixel steps.
- **Test:** per pixel, after coverage: a pixel is written, colour and
  depth, only when its depth is **strictly less** than the stored one. At
  equal depth the first triangle drawn stays. Opaque triangles therefore
  give the same image in any order, except where two have exactly the same
  depth at a pixel centre.
- **Limits:** the same as the target (1..1024 × 1..1024, so at most
  4 MiB); only `width × height` values are ever written.

## Textures

`kos_g3d_set_texture(ctx, tex)` checks the description (power-of-two sizes
up to 1024, stride, non-null aligned pixels): an invalid one is rejected
with `KOS_GFX_E_INVALID` and the current texture stays. Triangles drawn
while a texture is set take their colour from it and ignore the vertex
colours; `kos_g3d_set_texture(ctx, NULL)` returns to vertex colours. The
texture is not copied and must stay valid while it is set.

**Tinted textures (version 4).** `kos_g3d_set_texture_mode(ctx,
KOS_G3D_TEXTURE_MODULATE)` multiplies each channel of the texel by the
vertex colour, interpolated across the triangle as for an untextured one:
`round(texel × colour / 255)`. White leaves the texel as it is, `0x808080`
halves it, black makes it black. It is how a program lights and shades
textured surfaces: light per vertex, fog, coloured lamps, a flash, without
painting darker copies of its textures. `KOS_G3D_TEXTURE_REPLACE` (the
default) is the behaviour of earlier versions. The mode does not affect
untextured triangles.

- The CPU renderer always has it. On the virtio-gpu it is a fragment shader
  that multiplies the texel by the colour (`KOS_G3D_CAP_MODULATE`). On a
  device without that capability the call returns `KOS_GFX_E_UNSUPPORTED`
  and the mode stays as it was.
- The mode is kept in the context's culling word (low byte: culling), so
  the context keeps its size: kcc programs fix it, and the kernel's copy of
  the library writes into theirs. kcc programs reach the function through a
  new entry at the end of the system call table.
- On the CPU, the colour is interpolated as in untextured triangles and the
  product rounds exactly (`(x + (x >> 8)) >> 8` with `x = t × c + 128`, no
  division). It costs three multiplications per pixel. Colours are linear
  along each stretch of up to 16 pixels, so when both of its ends round to
  0..255 the pixels in between are drawn without clamping each channel.
  [Ceniza](ceniza.md) lights its world this way: about 3 ms a frame of its
  22 at 320x240 under QEMU.

The tests check it exactly: with one colour, every pixel is
`round(texel × colour / 255)`; under a white texture, varying colours give
the very pixels of the same triangles without a texture (200 random pairs);
a checkerboard under varying colours is, pixel for pixel, the texel times
the untextured colour. The boot check of the virtio-gpu draws a tinted wall
behind its cube and compares it with the CPU's.

**Perspective correction.** `u`, `v` are interpolated linearly in clip
space while clipping, which is exact in 3D. On screen they are not linear,
but `u / w`, `v / w` and `1 / w` are; per polygon:

- `1 / w` is scaled to `q = 2^24 × w_min / w` (so `1 ≤ q ≤ 2^24`),
- the coordinates are converted to texel units (16.16) and moved by whole
  repeats so the smallest is between one and two repeats (the image is the
  same, the numbers stay positive). A triangle may span at most 16384
  texels; beyond that its coordinates are clamped.

The rasterizer interpolates `q`, `u × q` and `v × q` as planes (64-bit,
scaled to keep the products in range). Where it needs an exact coordinate
it divides: the quotient always fits 32 bits, so on i386 it is a single
`divl` instruction, and plain C division on the build machine, which gives
the same result. The texel is then the integer part masked by the size.

It does not divide at every pixel. Along a span, the coordinates are exact
at the ends of stretches of at most 16 pixels and linear in between (in
32-bit integers). A stretch is halved until the straight line moves the
texture by less than 1/8 of a pixel (`G3D_SPAN_ERR_SHIFT`). Along a stretch
of `n` pixels, `u = (u q) / q` is a hyperbola, and its largest distance
from the line through its ends is at most
`|u1 − u0| × |q1 − q0| / (4 × min(q0, q1))` texels. The texture moves
`|u1 − u0| / n` texels per pixel, so in pixels that is
`n × |q1 − q0| / (4 × min(q0, q1))`: the same for `u` and `v`, whatever the
texture's size or scale, and the check is one multiplication. A wall facing
the camera (`q` constant) takes whole 16-pixel stretches; a floor seen at a
grazing angle, shorter ones.

A bound in texels instead (tried first: 1/8 of a texel) moves the edges of
a magnified texture by up to two pixels, where one texel covers many. The
tests compare every pixel with an exact reference in doubles and allow a
different texel only where a texel boundary lies within 1/8 of a pixel
along the row (or within rounding of the centre). The golden textured cube
is the same as with a division at every pixel; against the virtio-gpu's
float renderer, at most 30 pixels of the boot scene land on a neighbour's
texel (6 with exact division, 112 with the texel bound).

## Demo: `cube3d`

`kernel/application/cube3d.c` builds an ELF32 demo for the protected
shell and a separate explicit legacy executable. The protected demo links
`libgfx3d/user_device.c`, presenting through validated Ring 3 system calls,
like `gputri` and `gpuscene`. It renders a textured cube in perspective and
shows it with `kos_g3d_present`: it never touches the framebuffer.
On the protected desktop, from a terminal:

```text
root@kos:/# cube3d               # 320x240, auto: VirGL if ready, otherwise CPU
root@kos:/# cube3d --hardware    # requires a ready 3D device
root@kos:/# cube3d --software    # force CPU
root@kos:/# cube3d 320 240 --bench 20 --log /home/users/0/gpu.txt
```

The protected demo currently accepts dimensions from 64x64 to 320x240.
It uses one device-owned frame or a presentation-time copy, not a readback
after every individual draw. `--copy` therefore uses CPU in protected auto
mode and fails in forced hardware mode. The explicit legacy demo retains
its older 640x480 limit and per-draw readback option.

`--bench SECONDS` spins on its own and quits after 2 s of warm-up plus that
many seconds. `--log FILE` adds one line with the renderer and the times
per frame (frame, render, present, in microseconds). Together they are what
[the GPU profile](virtio_gpu.md#host-gpu-or-host-cpu) runs.

| Key | Action |
|---|---|
| arrows | turn the cube (held: 90 degrees per second) |
| space | stop / start spinning on its own |
| `z` / `x` | camera closer / farther |
| `t` | texture or vertex colours |
| `m` | texture tinted by the vertex colours on / off (version 4) |
| `c` | back-face culling on / off (starts off) |
| `d` | depth buffer on / off (starts on) |
| Esc, close button | quit |

It starts with culling **off**: the back faces are drawn and only the depth
buffer hides them. The frame is green while the window has the keyboard and
grey when it does not. Every 5 seconds, and on exit, it prints the frame
rate, the time per frame and the part of it spent rendering (clear and
draw), measured with `kos_uptime_us`. In text mode it says it needs the
desktop.

### Validation in QEMU

Booted headless and driven through QMP (keys and absolute mouse events),
with screenshots compared pixel by pixel over the window:

| Check | Result |
|---|---|
| The cube shows, textured, in perspective, in a window | yes (320x240 and 640x480) |
| Paused (space), 2 s apart | 0 pixels differ |
| Culling on with depth on | 0 pixels differ: depth alone hid the back faces |
| Depth off (culling off) | 4134 pixels differ: back faces drawn over front ones |
| Depth on again | 0 pixels differ from before |
| Right arrow held 1 s | 10454 pixels differ: it turned |
| Click on the terminal | frame turns grey, picture otherwise unchanged |
| Left arrow held while unfocused | 0 pixels differ: keys do not reach it |
| Click back on the cube, left arrow held | frame green, 13013 pixels differ |
| Close button | window gone, summary printed, exit code 0 |
| Esc | same |

### Measurements

For reference, not a promise: QEMU 8.2.2 with TCG (no KVM), `-smp 2`,
`-m 512`, `-vga std`, desktop at 1280x800, host Intel Core i7-9700F at
3.0 GHz, under WSL2. The cube spins on its own, culling off (12 triangles
reach the rasterizer, about half of them hidden by depth), 64x64 texture.

| Window | Program on CPU 0 (before) | Program on its own CPU (now) |
|---|---|---|
| 320x240 | 31 fps, 31.8 ms per frame (26.8 rendering) | 98 fps, 10.1 ms per frame (8.1 rendering) |
| 640x480 | 12 fps, 78.2 ms per frame (63.6 rendering) | 25 fps, 38.5 ms per frame (31.1 rendering) |

At first programs ran on CPU 0 together with the desktop, which took time
from the renderer. Now a program runs on a CPU of its own (see
[smp.md](smp.md)), and CPU 0 only does the compositing; with `-smp 4`, three
`cube3d` at once each keep about 90 fps at 320x240. The rest of each frame
is the copy into the window. Rendering scales with the pixels covered (four
times the pixels, about four times the time). With culling on fewer pixels
are shaded: the kcc example `cubo.c` (320x240, culling on, 32x32 texture)
went from about 46 fps to about 200.

With the 3D device, as of #51 (every draw copied back), same machine, `-vga vmware -device
virtio-gpu-gl-pci`, the host drawing with D3D12 on a GeForce GTX 1660 Ti;
each run 16 s:

| Window | 3D device | CPU (`--software`) |
|---|---|---|
| 320x240 | 92 fps, 10.8 ms per frame (8.9 rendering) | 95 fps, 10.4 ms (8.5 rendering) |
| 640x480 | 35 fps, 28.0 ms per frame (19.7 rendering) | 24 fps, 40.5 ms (32.9 rendering) |

"Rendering" includes copying the picture back from the device into the
program's buffer. Without that copy (#52), same machine and host GPU, a
640x480 window, each run 12-14 s:

| Route | Frames presented | Per frame (rendering) |
|---|---|---|
| shown by the device (`-vga none -device virtio-vga-gl`) | 276 fps | 3.6 ms (3.2) |
| copied once a frame (`-vga vmware -device virtio-gpu-gl-pci`) | 69 fps | 14.2 ms (3.4) |
| copied after each draw (`--copy`, two draws a frame since #52) | 20 fps | 49.9 ms (46.4) |
| CPU (`--software`) | 25 fps | 38.5 ms (35.0) |

These are the frames the program hands over. The desktop shows at most 30 a
second, and without a copy nothing waits for the GPU to finish one: the first
row is the cost of a frame for KOs, not the GPU's. Measuring that from the
host is #53.

Also checked there, with the device:

- depth, culling and texture keys, which start a new context when needed;
- the device lost while drawing, forced with a test build: auto prints
  `3D device lost, the CPU draws from now on` and goes on; `--hardware` prints
  `stopped (hardware mode): 3D device lost` and ends with code 1;
- its shell ended from System Process Monitor: no 3D context or resource
  stays.

## Using it from a program

- **Programs built with gcc** (`kernel/application`): `add_app(NAME GFX3D)`
  in `kernel/cmake/CMakeLists.txt` links the library into the program. The
  library needs nothing from outside itself: no libgcc, no libc, no
  floating point.
- **Programs compiled by kcc** (in KOs, from the shell or the IDE): kcc has
  no `long long`, which the library needs, so it cannot compile it. The
  kernel links the same objects and appends their functions to the syscall
  table (`g3d_*` after `gfx_close`); kcc's runtime declares the types and
  constants of `<kos/gfx.h>` and `<kos/gfx3d.h>` and calls through the
  table. The code still runs in the program's thread on its memory, as a
  linked library would. `KOS_FX(0.5)` needs floating point, so kcc
  programs write `KOS_FX_RATIO(1, 2)`.

  This is a deliberate exception to the scope of #4 ("the 3D renderer is
  linked with the application; no rasterizer is added to the kernel"): the
  copy in the kernel image is only a library for kcc programs, called from
  and running in their thread. The compositor still only receives finished
  XRGB8888 frames through `kos_gfx_present`, and programs built with gcc,
  such as `cube3d`, link their own copy.

Two examples for kcc are in `/home/examples`:

- `ventana.c` — 2D: a 320×200 window, a canvas drawn every frame and a
  square moved with the arrow keys.
- `cubo.c` — 3D: a textured cube spinning in a 320×240 window (arrows turn
  and zoom, space switches texture and vertex colours) that prints its
  frames per second on exit: 46 fps (21 ms per frame) in QEMU with TCG.

Open one with `ide cubo.c` and press F9, or run `kcc cubo.c` and `./cubo`
in a desktop terminal.

## Tests

The renderer is plain C, so its tests run on the build machine, without
QEMU or a window:

```sh
cmake --build ~/.cache/kos-system/build --target gfx3d_tests
G3D_TEST_PPM=/tmp/g3d cmake --build ~/.cache/kos-system/build --target gfx3d_tests   # also write the images
```

Both test programs are built with the address and undefined-behaviour
sanitizers, so a division by zero, an overflow or an out-of-bounds access
fails the run.

`kernel/tests/gfx3d/test_raster.c` compares the rasterizer pixel by pixel
with a reference written independently from the rules above (doubles, no
incremental stepping): coverage must match exactly and colours within one
level. It covers the inside of triangles with known pixel counts, shared
edges (a split quad, a fan of 24 triangles around an off-grid centre and
edges through pixel centres: every pixel drawn exactly once), triangles
outside the target, partly outside or huge (a canary frame and row padding
must stay untouched), zero-area triangles, both windings and the 64-bit
division. A fixed scene's hash guards against unnoticed changes.

`kernel/tests/gfx3d/test_pipeline.c` tests the maths and the geometry
stage:

- **Maths:** sine and cosine of all 65536 angles against libm, matrix
  products against doubles, the direction of each rotation, the
  perspective matrix (near plane at `z/w = 0`, far at 1, scale against
  `cot(fov / 2)` for every field of view from 1 to 179 degrees, bad
  arguments rejected) and `look_at`.
- **Camera and perspective, exactly:** scenes that project onto pixel
  boundaries, so the pixels are known: a square at depth 2 covers pixels
  16..47 of a 64×64 target; twice as far, 24..39; moving the camera or the
  model shifts it by the expected pixels; a 96×48 target keeps it square.
- **Against a reference:** a pipeline written independently in doubles
  (same matrices, Sutherland–Hodgman, point-in-polygon at pixel centres).
  Fixed point rounds differently, so a pixel may differ only when its centre
  is within 0.05 px of an edge. Compared: a turning cube drawn indexed with
  back faces culled, a floor crossing the near plane, a camera stepping
  through a triangle in 161 steps (no jumps between frames) and 400 random
  triangles and cameras.
- **Clipping:** attributes at a cut, geometry outside the view (behind the
  camera, including a triangle that would land on screen if divided by its
  negative `w`, past the far plane, on each side) paints nothing, a huge
  triangle fills the target exactly, triangles sharing clipped edges draw no
  pixel twice and leave no gap, and 200000 random clip-space triangles with
  extreme values all project inside the agreed domain.
- **Culling, errors** (a bad index draws nothing) and a fixed scene's hash.

`kernel/tests/gfx3d/test_depth.c` tests the depth buffer:

- **Order:** overlapping squares, two triangles piercing each other and 300
  random pairs drawn in both orders give identical colour and depth
  buffers.
- **Values:** the stored depth of a tilted quad is `z / w` at each pixel
  centre, against a ray–plane intersection in doubles (tolerance 2^-18 plus
  the depth change over 1/128 pixel, as corners are snapped to 1/256);
  equal depth keeps the first triangle; near the far plane depth stays
  ≤ 1 and geometry beyond it is not drawn.
- **Clearing:** after clearing between frames the far square of frame 2 is
  drawn whole; a colour-only clear leaves it hidden; `init` clears a buffer
  full of zeros; without a depth buffer triangles are painted in order.
- **Sizes and lifetime:** a buffer one value short, empty or misaligned and
  targets out of range are rejected, exact sizes accepted; nothing is
  written past `width × height`; after `destroy` calls fail and the old
  buffers are untouched. A fixed scene (two interpenetrating cubes) has a
  pinned hash.

`kernel/tests/gfx3d/test_backend.c` tests the backend choice (#44) with
a simulated device. The device can be put at any stage, with any
capabilities and size limit. When it draws, it hands the work to a CPU
context of its own: its pictures must equal the CPU renderer's, which
checks that the library passes it the right matrix, culling, texture and
vertices. It covers:

- **The choice:** every stage, capability set, size and interface version,
  in each mode (table-driven).
- **No device:** `kos_g3d_init` (as version 1 programs call it) gives the
  CPU; hardware mode fails with `NO_DEVICE` and leaves the context
  unusable.
- **A ready device:** chosen in auto and hardware mode, never asked in
  software mode. Invalid calls are rejected without reaching it.
  Initialising again without destroy closes its old context, and destroy
  closes it once.
- **Each unusable device:**
  - absent;
  - found only;
  - failed;
  - 2D only;
  - triangles only;
  - without textures;
  - too small;
  - `open` failing;
  - another interface version.

  For each, auto mode draws the right picture on the CPU and hardware mode
  is refused with that reason.
- **Frames left to the device:** the flag with a device that cannot present,
  one that copies and one that does not; the route reported; a loss found at
  `kos_g3d_present`, in auto and hardware mode.
- **Loss in auto mode,** at the clear and at each draw of a frame:
  - reported once;
  - the device context closed;
  - the CPU depth buffer cleared at that moment;
  - the frame drawn again is identical to the CPU's, without the device.
- **Loss in hardware mode:**
  - every clear and draw fails and no pixel changes;
  - setting state still works;
  - destroy does not close twice;
  - a new hardware `init` is refused.
- **Options and info:** unknown mode or flag, short structures (only
  `struct_size` bytes are written), a bad target refused before the
  device is asked, long device names cut, and every reason's text.

`kernel/tests/gfx3d/test_texture.c` tests texturing:

- **Exact mapping and edge UVs:** a square facing the camera covers pixels
  16..47, so each texel of an 8×8 texture must be exactly a 4×4 block, with
  texel (0, 0) at the top-left. Also checked pixel by pixel: UV 0..2
  (repeats twice), −1..0, 0.5..1.5 (wraps at 1), 1..0, coordinates around
  1000 and −2000, 4×1, 1×1, 64×64 (minified) and 1024×2 textures, padded
  texture rows, vertex colours and the texel top byte ignored.
- **Perspective:** a face turned 60 degrees, a floor crossing the near
  plane and 300 random triangles with UV −40..40 compared with a reference
  in doubles (ray through the pixel centre, barycentric weights of the hit
  in 3D). A pixel may differ only where the exact coordinate is within
  rounding of a texel boundary; none differs elsewhere. Affine mapping
  would differ at most of the turned face's pixels.
- **Invalid textures** (non-power-of-two, zero, over 1024, bad stride, null
  or misaligned pixels) are rejected and the current texture stays;
  `set_texture(NULL)` returns to vertex colours; UV spans of ±30000 are
  clamped without overflow. A textured cube's hash is pinned.

The untextured scenes of the other test programs keep their hashes.

The target first checks with `tests/gfx3d/check_no_libgcc.sh` that the
i386 objects need no symbol from outside the library.

The host build is 64-bit; a `lib/libc/stdint.h` shim in `tests/gfx3d/host`
maps the KOs header to the host's. Built for i386 the same scenes give the
same hashes.

## Example

`kernel/tests/gfx3d_example.c` is a minimal program (a spinning coloured
triangle in a window). The build compiles it as target `gfx3d_example`
with the applications' flags and `-Werror`; the demo of #15 is the
complete program.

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
