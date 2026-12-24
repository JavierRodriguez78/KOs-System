# virtio-gpu: PCI transport, control queue, VirGL contexts, resources, drawing and the desktop

Status: **#45 to #52 done.**

- **#45:** KOs finds a virtio-gpu in QEMU and starts it. It sets up the
  control queue and gets an answer to a simple query (the display
  information).
- **#46:** with the 3D variant (`virtio-gpu-gl-pci`) it reads the VirGL
  capability set, then creates a 3D context, uses it and destroys it. A
  2D-only virtio-gpu is never taken for a 3D device.
- **#47:** contexts hold vertex, index, color and depth resources backed
  by guest memory. Data is uploaded and read back, ordered by fences. Every
  size and wait is bounded, and a failure leaves nothing alive on the
  device.
- **#48:** the device draws a triangle into a texture. KOs sends the state,
  the shaders and one draw command, then checks every pixel.
- **#49:** `gputri` shows such a triangle in a window on the desktop.
- **#50:** it draws what [`<kos/gfx3d.h>`](gfx3d.md) draws: a matrix, depth,
  back-face culling and textures. A scene is compared with the CPU
  renderer's at boot, and by `gpuscene` in a window.
- **#51:** programs using `<kos/gfx3d.h>`, such as `cube3d`, draw with it
  when it is ready ([how it is chosen](gfx3d.md#backends)).

- **#52:** when the virtio-gpu is also the display, it puts the whole
  [desktop](#the-desktop-on-the-device) together, and 3D windows are shown
  without passing through memory. With another display card each frame is
  copied, and KOs says so ("diagnostic copy").

- **#53:** [a reproducible profile](#host-gpu-or-host-cpu) measures `cube3d`
  on the CPU, on llvmpipe and on the host's GPU, and checks from the host
  which of them really drew.

Tracking issue: #43. A physical card on a native boot (#54) is studied in
[native GPU](gpu_native.md): blocked for now, so the CPU draws there (#55
waits on it).

## Files

| File | What |
|---|---|
| `include/drivers/virtio/virtio_pci.hpp`, `src/drivers/virtio/virtio_pci.cpp` | VirtIO 1.0 over PCI and split virtqueues. Generic and testable: it only sees configuration space, registers, memory and a clock |
| `include/drivers/gpu/virtio_gpu_proto.hpp` | the virtio-gpu control protocol used so far |
| `include/drivers/gpu/virgl_probe.hpp`, `src/drivers/gpu/virgl_probe.cpp` | VirGL capsets and contexts. Pure protocol logic behind a `CommandPort` |
| `include/drivers/gpu/virgl_resources.hpp`, `src/drivers/gpu/virgl_resources.cpp` | 3D contexts, resources, transfers, fences and the boot self-test (`Gpu3d`). Pure protocol logic behind a `CommandPort` and a `DmaMemory` |
| `include/drivers/gpu/virgl_draw.hpp`, `src/drivers/gpu/virgl_draw.cpp` | the VirGL command stream (`CommandStream`), the boot triangle (`DrawTest`) and the one `gputri` shows (`TurningTriangle`) |
| `include/drivers/gpu/virgl_memory.hpp`, `src/drivers/gpu/virgl_memory.cpp` | the host card's memory (`MemoryMonitor`) |
| `include/drivers/gpu/virgl_scene.hpp`, `src/drivers/gpu/virgl_scene.cpp` | gfx3d's drawing with VirGL (`Scene3d`) and its check against the CPU renderer (`SceneCheck`, `SceneTest`) |
| `include/drivers/gpu/virgl_gfx3d.hpp`, `src/drivers/gpu/virgl_gfx3d.cpp` | the contexts programs open through gfx3d: the program's buffer, owners |
| `include/drivers/gpu/virgl_present.hpp`, `src/drivers/gpu/virgl_present.cpp` | the desktop's picture: programs' frames, the desktop over them, the pointer (`Presenter`) |
| `include/drivers/gpu/virtio_display.hpp`, `src/drivers/gpu/virtio_display.cpp` | the display the compositor uses: what changed, when to draw, giving the screen back |
| `include/drivers/gpu/gfx3d_device.hpp`, `src/drivers/gpu/gfx3d_device.cpp` | the device libgfx3d asks: state, locks, log |
| `include/ui/gpu_scene.hpp`, `src/ui/gpu_scene.cpp` | the `gpuscene` command |
| `include/ui/gpu_triangle.hpp`, `src/ui/gpu_triangle.cpp` | the `gputri` command: window, keys, timing |
| `include/drivers/gpu/virtio_gpu.hpp`, `src/drivers/gpu/virtio_gpu.cpp` | the kernel driver: PCI, mapping, DMA memory, the boot query, 3D probe, resource self-test and triangle, `gpuinfo` |
| `tests/virtio/test_virtio_pci.cpp` | transport host tests against a simulated device |
| `tests/virtio/test_virgl.cpp` | VirGL probe host tests against a simulated control queue |
| `tests/virtio/test_virgl_resources.cpp` | resource host tests against a simulated device and simulated memory |
| `tests/virtio/test_virgl_gfx3d.cpp` | the whole gfx3d library drawing with the simulated device |
| `tests/virtio/test_virgl_present.cpp` | the desktop on the device: windows, movement, closing, failures |
| `tests/virtio/scene_renderer.hpp` | the simulated renderer of the scene and gfx3d tests |
| `tests/virtio/test_virgl_scene.cpp` | depth, culling and texture host tests, against libgfx3d |
| `tests/virtio/test_virgl_memory.cpp` | card memory host tests, on the same simulated device |

## QEMU configurations

| Option | Result |
|---|---|
| (none) | `virtio-gpu: none`. Boot is unchanged |
| `-device virtio-gpu-pci` (with the usual `-vga std`) | **supported.** A second display device: the desktop stays on the VGA, and virtio-gpu answers its queue |
| `-vga none -device virtio-vga` | **supported.** The same device with VGA compatibility, as the only display. The desktop keeps using its VGA framebuffer (no scanout is set), and the queue answers |
| `-display egl-headless -device virtio-gpu-gl-pci` | **3D ready.** The 3D variant. It needs QEMU with an OpenGL display (`egl-headless`, or `sdl`/`gtk` with `gl=on`). With `-display none`, QEMU 8.2 refuses the device at start (`failed to open module ... qemu_egl_display`) |
| `-display egl-headless -vga none -device virtio-vga-gl` | **3D ready**, and [the desktop is drawn by it](#the-desktop-on-the-device) |

Only modern (VirtIO 1.0) devices are used, PCI ID `1AF4:1050`. virtio-gpu
has no legacy interface.

**VirGL on WSL.** `egl-headless` needs a DRM render node (`/dev/dri/renderD128`).
The user running QEMU must be allowed to open it: it belongs to the group
`render`. Without that, QEMU stops with `egl: no drm render node available`.
Once it can open the node, QEMU 8.2 on WSL renders with **llvmpipe** by
default: Mesa prints `MESA-LOADER: failed to retrieve device information`,
and the VirGL renderer string reads `LLVMPIPE (...)`. The host does the 3D
work on its CPU.

To use the Windows GPU, ask Mesa for its D3D12 driver and let it find
Windows' libraries:

```
GALLIUM_DRIVER=d3d12 LD_LIBRARY_PATH=/usr/lib/wsl/lib qemu-system-i386 ...
```

The string then names the GPU, e.g. `D3D12 (NVIDIA GeForce GTX 1660 Ti)`.

**In Docker** `make docker-run` does all this. With 3D the display is a
`virtio-vga-gl` (`VGA=auto`). `VGA=vmware` or `VGA=std` keeps that card as
the display and adds a `virtio-gpu-gl-pci`: the route with a copy.
`GPU=auto` (the default) picks what the host has:

| `GPU=` | Who draws | What the container gets |
|---|---|---|
| `d3d12` | the Windows GPU, from WSL | `/dev/dri`, `/dev/dxg`, `/usr/lib/wsl` (read only) |
| `dri` | a Linux GPU with a Mesa driver | `/dev/dri` |
| `soft` | the host's CPU (llvmpipe), to compare | `/dev/dri` |
| `off` | no virtio-gpu | |

The entrypoint first starts QEMU with nothing but the 3D device. If that
fails, it prints why; `auto` then boots without 3D, and a mode asked for by
name stops.

## Start-up

At boot `VirtioGpuDriver::Activate` runs with the other drivers, before
interrupts are enabled.

1. **PCI.** Find `1AF4:1050`. With none, log `virtio-gpu: none` and stop.
2. **Capabilities.** Walk the PCI capability list for the virtio
   structures: common configuration, notifications, ISR and device
   configuration. `ParseCaps` rejects:
   - a list with a pointer outside `0x40..0xFC`, or a loop (at most 48
     capabilities);
   - a BAR number above 5, or a structure that wraps around;
   - a common structure shorter than its 56 bytes;
   - a notification capability without its multiplier.

   A structure type that appears twice keeps the first. The device structure
   is optional.
3. **BARs.** Each BAR holding a structure must be a memory BAR below 4 GiB.
   Its size is read (all ones written, with memory decoding off) and every
   structure must fit inside it. At most two BARs, each mapped uncached in a
   64 KiB window at `0x15080000` / `0x15090000`, after the HDA registers.
   QEMU puts all four structures in BAR 4 (16 KiB). Register accesses are
   also checked against each structure's length.
4. **PCI command.** Memory decoding on. INTx off: completions are polled, so
   no interrupt line is claimed. Bus mastering on only once the queue
   memory exists.
5. **Initialisation** (VirtIO 3.1.1):
   - reset, then wait for `device_status` to read 0 (at most 100 ms);
   - `ACKNOWLEDGE`, then `DRIVER`;
   - read the 64 feature bits. `VERSION_1` is required. `VIRGL` is accepted
     when offered, so #46 needs no new negotiation;
   - write the accepted features and set `FEATURES_OK`. The device must
     keep it set.

   No MSI-X vectors are used.
6. **Device configuration:** the number of scanouts and capsets, read twice
   if `config_generation` changes during the copy.
7. **Control queue (queue 0).** A split virtqueue of 64 entries in one 4 KiB
   page:

   | Part | Offset | Size |
   |---|---|---|
   | descriptors | 0 | 1024 bytes |
   | available ring | 1024 | |
   | used ring | 1160 (4-byte aligned) | |

   The queue size is a power of two, no larger than the device offers, the
   driver allows (128) or the memory holds. The available ring sets
   `NO_INTERRUPT`. The cursor queue is not set up.
8. **`DRIVER_OK`**, then the query: `GET_DISPLAY_INFO`. The command and its
   408-byte response go through two more DMA pages, one each. The device
   must answer `OK_DISPLAY_INFO`.
9. **3D**, when `VIRGL` was accepted: see
   [3D capabilities and contexts](#3d-capabilities-and-contexts), then
   [resources, transfers and fences](#resources-transfers-and-fences) and
   [drawing](#drawing).

Boot log in QEMU (`-device virtio-gpu-pci`):

```
virtio-gpu: found at: 00:04.0
virtio-gpu: 2 queues, control queue 64 entries, 1 scanout(s), 0 capset(s)
virtio-gpu.features: VirtIO 1.0, virgl not offered
virtio-gpu.display: 1 enabled, first 1280x800, answered in 1394 us
virtio-gpu: control queue ready [ OK ]
```

`gpuinfo` in the shell prints the same and more:

```
virtio-gpu: ready (control queue answers)
  pci 00:04.0, 1af4:1050
  features offered 0x0000010130000002, accepted 0x0000000100000000
  VirtIO 1.0 yes, virgl not offered
  2 queues, control queue 64 entries, 1 scanout(s), 0 capset(s)
  display: 1 scanout(s) enabled, first 1280x800
  commands 1: 1 ok, 0 errors, 0 timeouts; GET_DISPLAY_INFO in 1394 us
```

## 3D capabilities and contexts

After `GET_DISPLAY_INFO`, the driver runs `Probe` (`virgl_probe.cpp`). It
needs `VIRGL` negotiated and at least one capset. Each step must succeed
before the next:

1. **`GET_CAPSET_INFO`** for each capset, at most 8.
2. **Choose:** `VIRGL2` (id 2) when present, else `VIRGL` (id 1), at its
   highest version. Version 0 does not count. Other capsets (Venus,
   gfxstream, cross-domain) are listed but never used.
3. **`GET_CAPSET`.** The answer must fit the 4 KiB response page; QEMU
   8.2's `VIRGL2` is 1384 bytes. It must hold at least a
   `virgl_caps_v1` (308 bytes) with `max_version` ≥ 1. KOs reads:
   - from v1: `glsl_level`, `max_render_targets`, `max_samples`;
   - from v2: `max_texture_2d_size` (offset 484) and `renderer` (offset 696,
     64 bytes). The string is cut to 63 characters, and bytes outside
     printable ASCII become `?`.
4. **`CTX_CREATE`** with debug name `kos-probe` and `context_init` 0
   (`CONTEXT_INIT` is not negotiated, so the context is VirGL).
5. **`SUBMIT_3D`** with an empty command buffer in that context: the context
   answers.
6. **`CTX_DESTROY`.**

`Ready3d()` also needs the [resource self-test](#the-boot-self-test) and
the [boot triangle](#the-boot-triangle) to pass. Programs
draw with the device only if the [boot scene](#the-check-and-its-tolerance)
was right too (`ReadyScene()`): what they are told in each case is in
[virtio-gpu as the device](gfx3d.md#virtio-gpu-as-the-device).

**Failures** give a reason, and leave nothing behind:

| Result | When |
|---|---|
| `NoVirglFeature` | the device does not offer `VIRGL` (`virtio-gpu-pci`): 2D only. No command is sent |
| `NoCapsets`, `NoVirglCapset` | no capset, or none of them VirGL |
| `CapsetRefused`, `CapsetTooLarge`, `BadCaps` | a capset query refused, a capset over 4 KiB (not asked for), or too short or versionless |
| `ContextRefused` | `CTX_CREATE` refused: there is nothing to destroy |
| `SubmitRefused` | the empty submit refused: the context is destroyed before returning |
| `DestroyRefused` | `CTX_DESTROY` refused |
| `QueueFailed` | a command got no answer within 500 ms. The driver resets the device (which drops its contexts) and sends nothing more |

**Virtual, not physical.** A context that answers proves that QEMU runs
VirGL, nothing more. The renderer string is what the host claims to render
with:

| String | Classified as |
|---|---|
| contains `llvmpipe`, `softpipe`, `swrast` or `software rasterizer` | software on the host CPU |
| any other name | reported by the host, not proven |
| none (a v1 capset) | not reported |

KOs never calls it a physical GPU. The host can check it:
[host GPU or host CPU](#host-gpu-or-host-cpu).

## Host GPU or host CPU

`tools/gpu_profile.py` (`cmake --build build --target gpu-profile`) boots
KOs in QEMU once per profile, on a new copy of the seed disk. Each boot uses
the LEGACY entry, because `cube3d` is a Ring 0 program. A desktop entry
runs `cube3d 640 480 --bench 20 --log /home/gpu.txt`: the cube spins for
2 s that are not counted (shaders, first uploads), then 20 s that are. The
tool then reads the result line from the disk:

| Profile | QEMU | Who draws |
|---|---|---|
| `cpu` | `-vga std` | KOs' CPU renderer |
| `soft-copy` | `-vga std -device virtio-gpu-gl-pci`, `GALLIUM_DRIVER=llvmpipe` | VirGL on the host's CPU; frames copied back to the VGA desktop |
| `soft-scanout` | `-vga none -device virtio-vga-gl`, llvmpipe | the same, with the desktop on the device (no copy) |
| `gpu-copy` | as `soft-copy`, with the GPU's driver | VirGL on the host's GPU, frames copied back |
| `gpu-scanout` | as `soft-scanout`, with the GPU's driver | VirGL on the host's GPU, no copy |

On WSL the GPU's driver is Mesa's d3d12 over Windows' D3D12
(`GALLIUM_DRIVER=d3d12`, `/usr/lib/wsl/lib`); elsewhere it is whatever Mesa
picks for `/dev/dri`, or what `--gpu-env NAME=VALUE` asks for.
`--profiles`, `--size`, `--seconds` and `--json FILE` choose the rest.

The guest only repeats the renderer string QEMU gives it, so the host
checks three things while each profile runs:

- the libraries QEMU loaded (`/proc/PID/maps`): `libd3d12`, `libdxcore` or
  NVIDIA's GL only load for a GPU. On Linux, Mesa's drivers are all inside
  `libgallium`, so there the libraries cannot tell a GPU from llvmpipe;
- the devices QEMU opened (`/dev/dxg`, `/dev/dri/renderD*`);
- with `nvidia-smi`, the GPU's load and memory while the bench runs,
  against a baseline taken before QEMU starts.

A profile counts as drawn by a physical GPU only when the renderer is not
software, QEMU has loaded a GPU's driver, and the GPU got busier (at least
5 points of load or 32 MiB more memory; Windows' own desktop moves the load
by about 3 points). Without telemetry the result is "not proven", never
"hardware".

QEMU 8.2, TCG, 2 CPUs, a 640x480 window, on an Intel Core i7-9700F with an
NVIDIA GeForce GTX 1660 Ti (driver 610.88), WSL2:

| Profile | Renderer (guest) | fps | Frame | Render | Present | Host GPU load | Verdict |
|---|---|---|---|---|---|---|---|
| `cpu` | KOs' CPU renderer | 61 | 16.3 ms | 13.1 ms | 3.1 ms | | CPU |
| `soft-copy` | LLVMPIPE (LLVM 20.1.2, 256 bits) | 111 | 9.0 ms | 1.9 ms | 7.1 ms | 3% → 3% | host CPU, not hardware |
| `soft-scanout` | LLVMPIPE (LLVM 20.1.2, 256 bits) | 507 | 2.0 ms | 1.7 ms | 0.2 ms | 4% → 4% | host CPU, not hardware |
| `gpu-copy` | D3D12 (NVIDIA GeForce GTX 1660 Ti) | 74 | 13.5 ms | 3.2 ms | 10.2 ms | 3% → 23% | physical GPU (memory +26 MiB) |
| `gpu-scanout` | D3D12 (NVIDIA GeForce GTX 1660 Ti) | 309 | 3.2 ms | 2.9 ms | 0.3 ms | 4% → 14% | physical GPU (memory +45 MiB) |

In both GPU profiles QEMU had `libd3d12.so`, `libd3d12core.so` and
`libdxcore.so` loaded and `/dev/dxg` open. The llvmpipe profiles had only
`libLLVM` and `libgallium`, and the GPU's load did not move.

What this shows:

- **Render** is the time to send a frame (`kos_g3d_draw_*`). It is about
  the same on llvmpipe and on the GPU (2-3 ms), and 4-7 times less than
  the CPU renderer's 13 ms under TCG, because the drawing leaves the
  emulated CPU.
- **Present** decides the rest. A copy back of 640x480 costs 7 ms on
  llvmpipe and 10 ms through D3D12, because Windows sends the pixels back
  through WSL. Without a copy (`-vga none -device virtio-vga-gl`), present
  costs 0.2-0.3 ms.
- **For a cube**, llvmpipe beats the GTX 1660 Ti (507 against 309 fps). Each
  submission through WSL's D3D12 costs more than drawing a few hundred
  pixels on the host's CPU. The GPU only pays off in bigger scenes, where
  the CPU would run out of cores.

**Contexts for later steps.** `OpenContext(name, &id)` and `CloseContext(id)`
hand out ids 1..32 (see [resources](#resources-transfers-and-fences)).

Command and response now use one 4 KiB DMA page each, so a capset up to
4072 bytes fits.

Boot log in QEMU (`-display egl-headless -device virtio-gpu-gl-pci`):

```
virtio-gpu: 2 queues, control queue 64 entries, 1 scanout(s), 2 capset(s)
virtio-gpu.features: VirtIO 1.0, virgl offered
virtio-gpu.display: 1 enabled, first 1280x800, answered in 30487 us
virtio-gpu: control queue ready [ OK ]
virtio-gpu.virgl: capset VIRGL2 v2 (1384 bytes), GLSL 450, 8 render targets, tex 16384
virtio-gpu.host-renderer: "LLVMPIPE (LLVM 20.1.2, 256 bits)" (software on the host CPU)
virtio-gpu.3d: context created, used and destroyed in 21571 us
virtio-gpu.resources: 3 cycles: 12 resources, 21 transfers, 12 fences in 64408 us
virtio-gpu.draw: triangle 128x64: 1 DRAW_VBO in 2 submits, 94341 us
virtio-gpu.draw: correct pixels: 2230 inside, 5458 outside (504 at edges not judged); center 0xFF565356, background 0xFF400080
virtio-gpu.draw-backend: VirGL, drawn by the host with "LLVMPIPE (LLVM 20.1.2, 256 bits)" (software on the host CPU)
virtio-gpu: VirGL 3D ready (virtual GPU) [ OK ]
```

With `-device virtio-gpu-pci`:

```
virtio-gpu: 3D not used: the device does not offer VIRGL (2D only)
```

`gpuinfo` adds:

```
  capset 0: VIRGL (id 1), version 1, 308 bytes
  capset 1: VIRGL2 (id 2), version 2, 1384 bytes
  3D: VirGL ready (virtual GPU in QEMU), probe 14484 us, 0 context(s) open
  resources: self-test 64408 us; 0 alive (0 KiB), 14 created, 14 destroyed
  transfers 24, fences 14 (last 14), nothing stuck
  drawing: boot triangle correct, 94341 us; 2 submits, 1 DRAW_VBO since boot
  virgl caps v2 from VIRGL2: GLSL 450, 8 render targets, 4 samples, tex 16384
  host renderer: "LLVMPIPE (LLVM 20.1.2, 256 bits)" (software on the host CPU)
```

or `3D: no, <reason>`, plus the failed command and its answer.

The first command on a VirGL device is slow, because QEMU starts its
renderer then: about 30 ms with llvmpipe, 280 to 400 ms with an NVIDIA GPU
behind D3D12 in WSL. That one may take up to 5 s, later ones 500 ms.

## Resources, transfers and fences

`Gpu3d` (`virgl_resources.cpp`) owns the 3D contexts and their
resources. Like the probe, it sees the device only through a
`CommandPort`, and guest memory only through a `DmaMemory`. The driver
holds one instance and serialises every call with a spinlock. Its
`OpenContext`, `CloseContext`, `CreateResource`, `DestroyResource`,
`ResourceData`, `Upload`, `Download` and `Fence` forward to it.

**Resources.** Six kinds, and a [scanout](#the-desktop-on-the-device):

| Kind | Target | Format | Bind |
|---|---|---|---|
| vertex | buffer, `width` bytes, height 1 | `R8_UNORM` (64) | `VERTEX_BUFFER` |
| index | buffer, `width` bytes, height 1 | `R8_UNORM` (64) | `INDEX_BUFFER` |
| color | 2D texture | `B8G8R8A8_UNORM` (1) | `RENDER_TARGET \| SAMPLER_VIEW` |
| depth | 2D texture | `S8_UINT_Z24_UNORM` (20) | `DEPTH_STENCIL` |
| float | 2D texture, 16 bytes a pixel | `R32G32B32A32_FLOAT` (31) | `RENDER_TARGET \| SAMPLER_VIEW`, for [computing](gpu_compute.md) |
| weights | as float | the same | the same; no guest memory of its own (#275) |

Creating one takes three commands; a refusal undoes what came before it:

1. `RESOURCE_CREATE_3D`, with a device-wide id from 1 to 128;
2. `RESOURCE_ATTACH_BACKING`: zeroed guest memory, whole pages from the
   kernel heap. Adjacent physical pages are merged into one range. The
   device is given exactly the bytes in use, not the rounding;
3. `CTX_ATTACH_RESOURCE`. virglrenderer transfers in a context only
   resources attached to it.

Destroying one: `CTX_DETACH_RESOURCE`, then `RESOURCE_UNREF`. QEMU also
takes the backing back on `RESOURCE_UNREF`, so the memory is freed only
once that is answered. `CloseContext` destroys the context's resources
first, then sends `CTX_DESTROY`.

**Weights** live on the device only. To fill or read one, `Stage` lends it the
guest memory of another resource of the context (`RESOURCE_ATTACH_BACKING`)
and `Unstage` takes it back (`RESOURCE_DETACH_BACKING`). Meanwhile `Upload`
and `Download` move whole rows through the start of that memory, as many as
fit. Destroying the lender ends the loan first; if the device refuses, that
memory is never freed.

**Limits.** Each is checked before anything is sent:

| What | Limit |
|---|---|
| contexts | 32 |
| resources | 128 on the device, 32 per context |
| one resource | 8 MiB (a 1920×1080 color buffer fits) |
| all backing together | 32 MiB |
| one weights texture | 64 MiB, on the device |
| everything on the device | 256 MiB; only weights are refused for it, never the desktop |
| a texture side | the caps' `max_texture_2d_size` (16384 in QEMU 8.2), else 2048 |
| backing ranges | 254: one `ATTACH_BACKING` must fit the 4 KiB command page. A heap so fragmented that a resource needs more gets `Fragmented` |

**Transfers.** `Data()` is the guest copy: 4 bytes a pixel for textures
(16 for float ones), rows `width` pixels apart. A `Region` selects part of it: bytes
`x..x+w` for buffers, a rectangle for textures. With none, the whole
resource. Regions are checked without overflow.

- **`Upload`** sends `TRANSFER_TO_HOST_3D`. When it returns the device has
  copied the data, and the guest copy may change again.
- **Buffers are not synchronized.** virglrenderer writes them with
  `GL_MAP_UNSYNCHRONIZED_BIT`: an upload over vertices that a draw has not
  read yet changes that draw. Use another part of the buffer, or `Fence`
  first. llvmpipe hides the mistake; a real GPU does not.
- **`Download`** sends `TRANSFER_FROM_HOST_3D` with a fence. When it
  returns, the guest copy holds the result of all the work sent before.
- **Depth cannot be read back.** QEMU 8.2's virglrenderer (llvmpipe)
  answers a depth read-back with zeros, so `Download` refuses depth
  resources (`BadArgs`) and sends nothing. Depth contents come from
  clearing and drawing (#50).
- **The depth format is 20**, `S8_UINT_Z24_UNORM`. virglrenderer does not know
  19, `Z24_UNORM_S8_UINT`. QEMU still answers OK, and whatever uses the
  resource later draws nothing.

The box gives `x, y, w, h` (`z` 0, `d` 1). `offset` is where the box
starts in the guest copy: `x` for buffers, `y × stride + x ×` the
bytes of a pixel for textures. The stride is 0 for buffers.

**Fences.** `Fence(ctx)` sends an empty `SUBMIT_3D` with `FLAG_FENCE`.
QEMU holds the answer until virglrenderer has finished all the work before
it. It polls fences every 10 ms, so a fence costs a few milliseconds.

- **Ids:** fence ids increase across all contexts, because QEMU 8.2 keeps
  one timeline.
- **Echo:** the answer must echo `FLAG_FENCE` and the fence id. Otherwise
  the result is `BadFence`.
- **Range:** virglrenderer keeps 32-bit fence ids, so they stop at
  `0x7FFFFFFF` (`TooMany`). At 100 fences a second that is 248 days.

Every wait is the control queue's 500 ms.

**Failures** return a reason (`Gpu3dResult`). `Stats` records the last
command refused or unanswered and what it answered.

| Case | What happens |
|---|---|
| a bad size, region, context or resource; a limit reached; no memory | refused before anything is sent |
| `RESOURCE_CREATE_3D` refused | the memory is freed |
| `ATTACH_BACKING` or `CTX_ATTACH_RESOURCE` refused | `RESOURCE_UNREF`, then the memory is freed |
| `RESOURCE_UNREF` refused | the resource is *stuck*: its id is never handed out again. Its backing is abandoned if the device may hold it, and freed if `ATTACH_BACKING` had been refused |
| `CTX_DETACH_RESOURCE` refused | `RESOURCE_UNREF` still runs. When answered, the resource is gone and only the detach is reported |
| `CTX_DESTROY` refused | the context id is free anyway |

**Losing the device.** A command with no answer within 500 ms makes the
driver reset the device, which drops every context and resource. `Gpu3d`
then marks itself *lost*:

- every call returns `Lost` and nothing more is sent;
- `CloseContext` still frees the id;
- memory the device had been given is *abandoned*, never freed or reused,
  in case the device ignored the reset. This matches the driver's own DMA
  pages. Memory the device never saw is freed.

`gpuinfo` shows how much was abandoned or stuck.

### The boot self-test

After the probe, the driver runs `SelfTest` three times. Each cycle:

1. opens a context;
2. creates a 4196-byte vertex buffer (two pages), a 1536-byte index
   buffer, and 64×48 color and depth textures;
3. fills each with a pattern and uploads it;
4. sends a fence;
5. clears the guest copies, then downloads and compares the buffers and
   the color texture (not depth, which cannot be read back);
6. closes the context.

Afterwards no context, resource or byte of backing may be left.

In QEMU this takes about 64 ms: 12 resources, 21 transfers and 12 fences.
`Ready3d()` needs it to pass. If it fails, the log names the step, the
resource kind and the command that failed:

```
virtio-gpu: 3D not used: resources failed: <reason> at <step> (<kind>), cycle <n>; command 0x... answered ...
```

For a comparison it also gives the first byte that differs.

QEMU prints `Unknown format is 19` once per depth texture, while creating
it. The likely source is virglrenderer trying a GBM buffer first, which
has no such format, before it falls back to a GL texture. The creation is
answered `OK_NODATA`, and the texture is uploaded, attached and freed
normally.

## Drawing

`Gpu3d::Submit(ctx, dwords, count)` sends VirGL commands with `SUBMIT_3D`;
`CommandStream` (`virgl_draw.cpp`) builds them. Each command is a header
dword (`command | object type << 8 | length << 16`) and `length` dwords
more.

- **Size:** one submit carries at most 1016 dwords, what fits the 4 KiB
  command page.
- **Whole commands:** `Submit` walks the headers first. Lengths that do not
  add up to `count` are `BadArgs`, and nothing is sent.
- **Overflow:** a command that does not fit a `CommandStream` is left out
  whole, and `Overflowed()` stays true.
- **Counts:** `Stats.submits` and `Stats.draws` count the buffers the device
  took and the `DRAW_VBO` commands in them.
- **Rejected commands are silent.** QEMU answers `OK_NODATA` even when
  virglrenderer rejects a command or a shader. `Ok` from `Submit` only means
  the buffer was taken. The proof that something was drawn is the pixels.
- **No FPU:** floats are built as bits from integers (`F32(n, shift)` is
  n / 2^shift).

Shaders travel as TGSI text, which virglrenderer translates to GLSL.

### The boot triangle

After the resource self-test the driver runs `DrawTest`, in a context of
its own:

1. create a 128×64 color target and a 96-byte vertex buffer. The buffer
   holds three vertices with position and color: red, green and blue.
   Upload it;
2. first submit: blend, rasterizer, depth/stencil, the two shaders, vertex
   layout, surface, framebuffer, viewport, vertex buffer, and a `CLEAR` to
   the background. Read back: **every pixel must be the background**;
3. second submit: **a single `DRAW_VBO`**. Read back and check each pixel:

   | Pixel center | Expected |
   |---|---|
   | inside, a pixel or more from every edge | the color interpolated from the three corners |
   | outside, a pixel or more from an edge | the background |
   | nearer to an edge | not judged: rasterizers may differ |

   The tolerance is 4 of 255 per channel.
4. close the context; nothing may be left.

The two submits differ only in the draw, so the triangle can only come from
it. The guest copy is overwritten before each read-back, so old data cannot
pass. KOs writes three vertices and judges pixels; its CPU renderer is not
involved. The triangle has no symmetry and the target is not square, so a
flipped or swapped axis fails too. The viewport puts y = +1 on row 0.

It takes about 90 ms in QEMU with llvmpipe, shader compilation included.
The log names the backend: VirGL and the host's renderer. *Who* rasterizes
on the host is the host's claim: here it is llvmpipe, the host CPU, so this
shows a virtual GPU drawing and not a physical one (#53).

`Ready3d()` needs it to pass. If it fails, boot goes on without 3D:

```
virtio-gpu: 3D not used: drawing failed: <reason> at <step>, pixel x,y is 0x..., expected 0x...
virtio-gpu: 3D not used: drawing failed: <reason> at <step>; command 0x... answered ...
```

## Showing it: `gputri`

As of #424 the protected command `/bin/gputri.uelf` uses the ordinary
Ring 3 `<kos/gfx3d.h>` API and its own 240×180 window and colour buffer.
The rotation runs until Escape, a window close, or `--seconds N`.
Space toggles the triangle, without closing the surface. Auto mode chooses
the virtual 3D device when available and otherwise the CPU; `--software`
forces the CPU and `--hardware` refuses unavailable 3D. A lost virtual
device in auto mode causes an explicit CPU fallback. The host renderer
reported by `gpuinfo` is not proof of physical GPU acceleration.
Window and 3D context ownership is enforced by the existing Ring 3
syscall layer; closing or reaping the process releases its resources.

### Historical kernel diagnostic (#49)

The following describes the original internal diagnostic harness, retained
as driver/laboratory code, not the current Ring 3 command. Its raw
`DRAW_VBO`/read-back checks are still useful for understanding the backend.

Type `gputri` in a desktop shell, with QEMU started with a VirGL device
(`-display gtk,gl=on` or `sdl,gl=on` to look at it, and `-device
virtio-vga-gl` or `virtio-gpu-gl-pci`). A 320×240 window shows a triangle
that turns 40 degrees a second, with a red, a green and a blue corner.

| Key | What it does |
|---|---|
| Space | leaves the `DRAW_VBO` command out of the frames, or puts it back |
| Esc, or the close button | closes it. It can be started again |

Each frame:

1. **The virtual GPU draws:** KOs uploads three vertices, sends a clear and
   one `DRAW_VBO`, and waits for a fence;
2. **Read back (diagnostic):** one `TRANSFER_FROM_HOST_3D` of the whole
   target, always 300 KiB. This is bounded and slow by design, not the way
   to present 3D: that is [below](#the-desktop-on-the-device). The window title says `(read back)`;
3. the copy is checked and handed to the desktop like any program's frame
   (`appgfx::Present`).

**Rasterized by the GPU, or just copied?** KOs never writes the pixels of
the triangle. To show it, `gputri` starts with the same frame twice, first
without its `DRAW_VBO`. The vertices, the clear, the fence and both copies
are the same:

```
gputri: drawn by VirGL on the virtual GPU; host renderer "LLVMPIPE (LLVM 20.1.2, 256 bits)" (software on the host CPU)
gputri: same copies without DRAW_VBO: 0 triangle pixels; with it: 11970 (expected about 11972)
gputri: the virtual GPU rasterizes the triangle; KOs only copies the finished picture
gputri: Space leaves DRAW_VBO out / puts it back, Esc closes
```

Space does the same by hand: the triangle goes, the copies go on. Every
frame is checked too: with the draw, the area within 3% and the mix of the
three colors at the center; without it, background only. On exit:

```
gputri: 75 frames, 62 DRAW_VBO, 0 frames with wrong pixels
gputri: per frame: GPU draw 6440 us, read back 501 us (300 KiB, diagnostic only), present 1644 us
```

The lines also go to the kernel log. As with the boot triangle, this shows
the *virtual* GPU drawing; what the host uses for it is the renderer named.

**Limits and cleaning up:**

- About 16 frames a second. The control queue is polled with interrupts
  off, so each frame holds one CPU for some milliseconds.
- At most four at once.
- Closing frees the context, its resources and their memory (`gpuinfo`
  shows 0 alive).
- If its thread is killed, the desktop closes the window, and the next
  `gputri` frees the context it left.
- A lost device, a refused command or a window error ends it with the
  reason. The desktop does not depend on it.
- Without 3D it says so and draws nothing: there is no CPU fallback.

The code runs on the driver's `Gpu3d` through `VirtioGpuDriver::With3d`,
one step at a time.

## Depth and textures

`Scene3d` (`virgl_scene.cpp`) draws what [`<kos/gfx3d.h>`](gfx3d.md) does,
with the same arguments and rules. `gfx3d_device.cpp` offers it to the
library: see [virtio-gpu as the device](gfx3d.md#virtio-gpu-as-the-device). It is
not a general OpenGL: there is no blending, lighting, mipmaps or other
formats.

| gfx3d's rule | With VirGL |
|---|---|
| view volume `0 <= z <= w` | the matrix's z row is sent as `2 z - w`, for `-w <= z <= w` |
| nearer wins, equal does not | depth test `LESS`, 24 bits, cleared to 1 |
| what lies on the far plane is drawn | the viewport ends at `1 - 2^-20` |
| the front is counter-clockwise on screen | `front_ccw`; one rasterizer object per culling mode |
| colors are interpolated across the screen | `LINEAR` input |
| textures in perspective, nearest texel, repeating | `PERSPECTIVE` input, a sampler with both |
| a texture's top byte is ignored | the sampler view reads alpha as 1 |

- **Vertices:** 24 bytes each, indices resolved. The buffer holds 3072. Each
  draw uses a part not used since the last fence; when it is full, a fence,
  and from the start. A larger draw is split.
- **Texture coordinates:** whole repeats are taken off per triangle, so far
  coordinates keep their precision.
- **Textures:** the last four stay on the device. Each draw compares the
  program's texels with the copy sent, and sends them again only if they
  changed. With no room left, the older ones go.
- **Matrix:** four shader constants. The vertex shader multiplies.

### The check, and its tolerance

After the boot triangle, one 200 x 150 scene is drawn by the device and by
the CPU renderer, from the same calls: a textured cube, a triangle through
it, a floor tilted away with a repeating texture, and behind them a wall
whose texture is tinted by its vertex colours (`KOS_G3D_TEXTURE_MODULATE`:
a fragment shader that multiplies the texel by the colour). The nearest is
drawn first, so without a depth test the floor and the wall cover the rest.

Two renderers do not round alike. Each pixel is one of these:

- **same:** each channel within 3 of 255 of the CPU's;
- **moved:** not so, but one of its 8 neighbours in the CPU's picture is. It
  is an edge, of a triangle or a texel, that fell on the other side of a
  pixel's center;
- **wrong:** neither. A face seen almost edge on can give one or two.

The scene is right with at most 6 wrong and 1% (300) moved, of 30000.

| Host renderer | Moved, at boot | Historical kernel `gpuscene` while turning |
|---|---|---|
| llvmpipe | 8 | at most 9, every frame right |
| D3D12, GeForce GTX 1660 Ti | 8 | at most 14, every frame right |
| D3D12, with the tinted wall and textures in stretches of up to 16 pixels ([gfx3d](gfx3d.md#textures)) | 26 | |

The host tests measure the other side: each kind of mistake tried there (see
[Tests](#tests)) is over twice a limit.

```
virtio-gpu.scene: 200x150, against the CPU renderer: 29992 pixels the same, 8 moved, 0 wrong; 123263 us
virtio-gpu: depth and textures ready [ OK ]
```

If it is not right, the log and `gpuinfo` say what failed and the first wrong
pixel, and `VirtioGpuDriver::ReadyScene()` stays false. The rest of 3D goes
on.

### Seeing it: `gpuscene`

As of #425, `/bin/gpuscene.uelf` is a protected Ring 3 executable.
The same scene data used by the boot pixel-verification test now lives in
`<kos/gfx_scene_reference.h>`. Both halves use libgfx3d, with the CPU
reference rendered into a private texture and composited onto the right
half of a 320×120 surface. The left 160×120 view is rendered by the
selected virtual GPU or CPU backend; the right view is always the CPU
reference of the same angle. Both halves are presented through the
ordinary window API. The CPU texture upload is measured separately.

Space pauses/resumes; Escape, window close, or `--seconds 1..60` exits.
Auto chooses a compatible 3D device or CPU; `--software` forces CPU, and
`--hardware` refuses unavailable 3D (including missing texture modulation).
A lost device in auto mode switches to CPU and relabels the window.

The program reports reference checksum and drawn pixels, CPU and selected
scene draw time, composition (including reference texture upload) and
present time, averaged over completed frames. These are elapsed software
times, not physical GPU timestamps. In CPU mode it also verifies the
left/reference pixels with the existing neighbour tolerance and the right
copy. Device-owned frames are intentionally not read in userland; GPU/CPU
visual comparison is done on QEMU screenshots, and the original driver
boot/host pixel tests still verify the shared geometry independently.

The table above describes the historical kernel-only diagnostic: it
used full device read-back and compared every frame. Its numbers are
not performance or equality claims from the new protected applet.

## The desktop on the device

When the virtio-gpu has 3D and is the display KOs booted on, the device
draws the desktop, and a 3D program's frame is never in the guest's memory.
"Is the display" means the boot framebuffer is in one of its BARs: QEMU with
`-vga none -device virtio-vga-gl`.

**One frame of the desktop** is one `SUBMIT_3D` with up to 18 textured
quads, drawn into a `Scanout` resource, then one `RESOURCE_FLUSH` of the
part that changed:

1. **the programs' frames,** opaque, from the window at the bottom to the
   one on top;
2. **the desktop** as the CPU drew it, over them, with alpha. It is
   transparent where a 3D frame is visible, so a window, a menu or a shadow
   on top of one comes out right;
3. **the pointer.**

The CPU sends only the rows of the desktop that changed. If nothing but a 3D
frame or the pointer did, it sends no pixels.

**References, not pointers.** A window keeps the program's gfx3d handle (a
number with a generation). The handle is turned into a resource while the
frame is put together, under the lock every 3D command takes. The frame of a
program that closed, or ended, is found to be gone and shows black. A later
program that gets the same slot has another handle.

**Order.** Each program has two color targets: it draws in one and the
desktop shows the other. `kos_g3d_present` swaps them. All commands go
through one queue, which the device runs in order, so a frame is drawn
before the desktop that uses it, and shown before the program draws there
again. No fence is needed, and nothing waits for the GPU.

**Before taking the screen** the same quads are drawn in a 32×16 target that
can be read back, and checked: which way is up, colors, alpha, clipping.
That is the only read-back of this route.

**The screen's own target is upside down.** virglrenderer keeps it bottom
up. It turns transfers over for such a target but not drawing, so KOs draws
it with the viewport turned over.

**If anything fails** (a command refused, no answer) the device is reset.
`virtio-vga` then shows its VGA framebuffer again and the CPU goes on drawing
the desktop there. 3D programs get `DEVICE_LOST`, as with any loss.

**When frames are copied.** KOs names each case:

| Case | Route | `cube3d` says | Read-backs |
|---|---|---|---|
| the virtio-gpu is the display | shown by the device | `frames shown by the device, no copy` | none |
| another card is the display | diagnostic copy | `frames copied from the device (diagnostic copy)` | one a frame |
| the program wants its pixels in memory (`cube3d --copy`, programs older than #52) | diagnostic copy | the same | one a draw |
| no 3D, or `--software` | the CPU draws | `frames drawn in memory` | none |

`gpuinfo` counts them:

```
desktop: drawn by this device; 349 frames, 233 without sending pixels, 330 uploads (45316 KiB)
program frames: 3599 shown without a copy, 0 by a diagnostic copy; 0 read-backs after a draw
```

**What it gives:** see the [measurements](gfx3d.md#measurements). The
desktop is put together 30 times a second at most, so a program that
presents more often has frames nobody sees.

**Limits.** 3D windows need a `kos_g3d_present` with
`KOS_G3D_FLAG_DEVICE_PIXELS`. The current Ring 3 `gputri` and `gpuscene` use
this path, avoiding a GPU read-back when the display supports it. The
historical kernel diagnostics read pixels explicitly. QEMU itself reads the screen on the host to send it by VNC
(`egl-headless`); that is outside the guest.

## Where it shows

- **System Hardware** (desktop): the Overview tab has a "3D" line with the
  host's renderer. The Graphics tab lists every PCI display adapter, what
  draws the desktop, and the 3D state: GLSL level, largest texture, the
  host's renderer, and what is in use now. The PCI tab names the device.
- **The desktop's CPU/MEM widget:** with 3D, two more rows, `GPU` and
  `VRAM`.
- **`lshw`** and **`hardware`** (terminal): a "Display devices"
  section with the same for each adapter.
- **`gpuinfo`** (terminal): the verified Ring 3 inventory in `/bin/gpuinfo.uelf`. It reads a bounded snapshot of the full driver report, including actual device state, renderer, resources and memory; no direct MMIO/queues.

Without 3D they give the reason, e.g. `the device does not offer VIRGL (2D
only)`. Programs read it with `kos_gpu_info()` from `<kos/gpu.h>`.

## Memory and use

**Memory.** VirGL's `GET_MEMORY_INFO` (command 50) makes the host write the
card's total and available memory, in KiB, to the guest pages of a buffer.
It is asked only when the caps have `CAP_V2_MEMINFO` and the host does not
draw in software: llvmpipe would report the host's RAM. The driver keeps one
context and one 4 KiB buffer for it, not counted in the "in use" figures,
and asks again when the answer is 2 seconds old. It takes about 1 ms.

*Available* is what the host's GL driver says this program, QEMU, can still
use. With D3D12 (WSL) that is the budget Windows gives QEMU, not the card's
free memory: 5179 MiB where `nvidia-smi` said about 4500 free. It does
follow what KOs allocates: each 8 MiB texture lowered it by 8.4 MiB. `VRAM`
in the widget is the part not available to KOs.

**Use.** VirGL does not tell a guest the card's load. `GPU` in the widget is
the share of time KOs spends waiting for 3D commands: 0% while KOs draws
nothing, whatever other programs do on the host. It includes copying data
and QEMU's own work, so it is an upper bound of the GPU's work for KOs.

`kos_gpu_info()` gives both: `memory_total_kib`, `memory_free_kib` and the
counter `busy_us`.

## Virtqueue

`Virtqueue::Submit` posts a chain of buffers, device-readable ones first.
It does this in order:

1. fill descriptors taken from a free list;
2. put the head in the available ring;
3. a compiler barrier, then bump the ring's index;
4. a full fence, then notify the device. The notification address is
   `queue_notify_off × notify_off_multiplier` in the notification
   structure.

`Wait` polls the used ring for its chain:

- **Other chains:** chains returned for other heads meanwhile are kept for
  their own `Wait`. Several commands may be in flight, returned in any order.
- **Checks on each returned element:**
  - the id must be a chain that was posted;
  - the length must not exceed that chain's writable bytes.

  Otherwise `BadUsed`.
- **The device asks for a reset:** if it sets `DEVICE_NEEDS_RESET`, `Wait`
  stops at once with `DeviceFailed`.
- **Indexes:** the 16-bit ring indexes wrap freely.

The driver's own copy of the chain links is used to free descriptors. The
walk is bounded by the queue size.

## Failures

Nothing here can stop the boot: every wait has a limit and every error
leaves the device alone.

| Wait | Limit |
|---|---|
| reset completes | 100 ms |
| the first control command is answered | 5 s |
| any later one | 500 ms |

Each failure gives a reason in the log (`virtio-gpu: not used: <why>`) and
in `gpuinfo`:

- no capability list, a malformed one, or a missing structure;
- an I/O BAR, a BAR above 4 GiB, an unassigned BAR, or a structure past
  the end of its BAR;
- no `VERSION_1` (a legacy device), a required feature missing, or
  `FEATURES_OK` refused;
- no queue 0, or no memory for it;
- a command timeout, a bad used element, or the device asking for a reset;
- `GET_DISPLAY_INFO` answered with an error.

**After a failure** the driver:

1. sets `FAILED`;
2. resets the device, so it stops reading our memory;
3. turns bus mastering off.

`Ready()` then returns false and `Command` refuses everything. A command
that timed out leaves its buffers posted. The DMA pages are therefore never
freed: the device could still write to them if it ignored the reset.

**Commands for later steps.** `VirtioGpuDriver::Command(cmd, len, resp,
len)` sends one command and returns the response type, or 0 when the
queue failed.

- It is serialised by a spinlock with interrupts off.
- Commands and responses are copied through their DMA pages, up to 4 KiB
  each.

## Tests

`cmake --build ~/.cache/kos-system/build --target virtio_tests` runs, with
ASan and UBSan:

- 73 transport checks;
- 87 VirGL probe checks;
- 609 resource checks;
- 325 drawing checks;
- 583 depth, culling and texture checks;
- 435 checks of gfx3d on the device;
- 1053 checks of the desktop on the device;
- 122 card memory checks.

The simulated device behaves like a real one:

- **Registers:** it keeps feature selects, status and per-queue registers.
- **Memory:** it reads the rings and buffers from a simulated RAM, through
  the physical addresses the driver programmed.
- **Answers:** it replies to virtio-gpu `GET_DISPLAY_INFO`, and to anything
  else with `ERR_UNSPEC`.
- **Timing:** it runs when the driver relaxes while polling, as a real
  device runs beside the CPU.

What is checked:

- **Capabilities:**
  - QEMU's layout, with MSI-X and PCI-cfg capabilities skipped;
  - no list, a loop, a pointer into the header, a missing notify;
  - BAR 6, a short common structure, a region that wraps, a notify without
    its multiplier;
  - duplicates (the first is kept), the device structure absent.
- **Initialisation:**
  - the status sequence;
  - the features accepted (`VERSION_1` and `VIRGL`; `EDID` offered but not
    taken);
  - a legacy-only device: `FAILED`, then a reset;
  - a required feature missing, `FEATURES_OK` refused;
  - a reset that never completes gives up after exactly 100 ms;
  - device configuration read across a generation change.
- **Queue set-up:**
  - the addresses and the ring layout the device is given;
  - shrinking to the memory, too little memory;
  - a size that is not a power of two;
  - an already enabled queue, a queue beyond `num_queues`, a queue of size 0.
- **Commands:**
  - `GET_DISPLAY_INFO` end to end;
  - 70000 commands on an 8-entry queue: the indexes wrap and no descriptor
    leaks;
  - three chains in flight, returned in reverse order;
  - an unknown command answered with an error;
  - a slow device.
- **Errors:**
  - a device that never answers: a timeout after exactly the limit, the
    buffers still posted until `Fail` resets it;
  - a bad id, a length longer than the buffer;
  - `DEVICE_NEEDS_RESET` noticed at once;
  - a chain too long for the free descriptors, writable before readable, a
    zero length, an empty chain, a queue never set up.

The VirGL probe runs against a simulated control queue. The queue keeps
the capsets and the live contexts, and counts malformed commands. It can
refuse any one command, or stop answering at it, as a timed-out queue
does. It then answers nothing more, and its contexts are gone.

What is checked:

- **QEMU's VirGL device** (`VIRGL` + `VIRGL2`, llvmpipe):
  - the exact command sequence and context id;
  - the fields read and the renderer classified as software;
  - no context left and no malformed command.
- **Other devices:**
  - `VIRGL` only: v1, no renderer;
  - Venus listed before `VIRGL2`;
  - a renderer with no NUL and control bytes;
  - 12 capsets, of which 8 are asked for.
- **No 3D:** `VIRGL` not negotiated (no command sent), no capsets, only
  Venus and cross-domain, a version-0 VirGL capset.
- **Capset errors:** each query refused, a capset too large for the buffer
  (not asked for), one shorter than v1, `VIRGL2` cut after v1 (usable),
  `max_version` 0.
- **Context errors:**
  - create refused: no destroy;
  - submit refused: destroyed anyway;
  - destroy refused.
- **Silence at each of the five commands:** `QueueFailed` naming it, and
  nothing sent after it.
- **Context helpers and the renderer classification.**

The resource tests run against a simulated device that keeps contexts and
resources as virglrenderer does: each resource has its parameters, its
guest backing and its own storage on the host. It reads the backing
through the physical addresses it was given, from simulated memory. That
memory hands out contiguous or scattered pages, and tracks what is still
allocated. The device checks every command (sizes, ids, ranges inside
allocated memory, a transfer outside the resource or not attached to the
context, fence ids that do not increase). It can refuse any command, or
stop answering at the n-th one of a type.

What is checked:

- **Lifecycle:**
  - each kind created with the right target, format and bind;
  - the backing is a single range of exactly the bytes used, and starts
    zeroed;
  - whole and partial uploads, with their offsets and strides;
  - fenced downloads with increasing fence ids;
  - depth: uploaded, never downloaded;
  - destroy and close: everything detached and unreferenced, all memory
    freed.
- **Many cycles:** 25 self-test cycles in a row, then 3 more on the same
  object. No leak: 100 allocations, 100 frees.
- **Backing:**
  - scattered pages, one range each, data intact;
  - exactly 254 ranges, then one page more: `Fragmented`, with nothing
    sent and the memory back;
  - a 1920×1080 color buffer as one range;
  - an allocation that fails, a page without a physical address.
- **Limits:**
  - zero sizes, a buffer of height 2, a texture over `max_texture`, over
    8 MiB, an unknown kind;
  - regions out of bounds or overflowing;
  - another context's resource;
  - 32 resources a context, 128 on the device, 32 MiB of backing, 32
    contexts;
  - no `Init`, or no memory.
- **Refusals:**
  - at each creation step: the steps before undone and the memory freed;
    the id reused afterwards;
  - a refused unref after a refused attach: stuck, with the backing
    abandoned or freed as appropriate;
  - destroy with the detach or the unref refused;
  - `CTX_DESTROY`, transfers and fences refused;
  - a fence answered without its id.
- **Weights:** loans, their errors and refusals, limits: `test_virgl_compute.cpp`.
- **Lost device:** silence at the first and at the second of each of the
  ten commands during a self-test.
  - The result is `Lost`, naming the command, and nothing is sent after.
  - Contexts, resources and bytes are back to zero.
  - The memory still allocated is exactly what was abandoned.
  - Afterwards every call is `Lost`, and silence before the device saw the
    memory frees it.
- **Self-test failures:** a corrupted read-back (with the byte reported),
  the depth texture refused in the second cycle, no device.

The drawing tests add a small renderer behind `SUBMIT_3D`. It checks every
command's length and handles, keeps the objects, and rasterizes in floating
point with its own code. A draw with state missing draws nothing and, as in
QEMU, is answered OK.

What is checked:

- **`F32`** against the compiler's floats; the dwords of each kind of
  command; overflow.
- **`Submit`:** the largest size, one dword more, truncated commands, draws
  counted by command, refusal, silence.
- **The triangle:** one draw sent and one done, nothing left; again with
  scattered memory.
- **Wrong drawing is found:** draws ignored, clears ignored, all commands
  ignored, y flipped, red and blue swapped, wrong size, colors ignored, a
  corrupted read-back.
- **Refusal and silence** at each command type.
- **The turning triangle:** 72 angles, each without and with the draw;
  which way is up; draws ignored; opened and closed 40 times, two at once;
  refusal, silence and a device lost while turning.

The depth and texture tests have a fuller renderer, again with its own code
in floating point: clipping, depth, culling, constants, samplers. libgfx3d is
the reference.

- **The scene** at boot's angle and at 74 others, twice round.
- **Mistakes that must be found:** no depth test, depth reversed or not
  cleared, culling swapped, affine textures, a linear filter, no repeat, u and
  v swapped, red and blue swapped, no texture, no matrix, one pixel to the
  right, colors in perspective, a triangle missing.
- **Rules:** the far plane, equal depths, each clear alone, each culling mode,
  no depth buffer.
- **Textures:** row stride, the top byte, changed in place, 30000 repeats
  either way, more than are kept, no room left.
- **Vertices:** draws larger than the buffer, indices, and no upload over
  vertices still in use.
- **Refusal and silence** at every command of the check.

The gfx3d tests use the public API only, with the device found as a program
finds it:

- **Modes:** auto, software and hardware with a ready device and with each
  state that is not; the pictures are compared with the CPU's.
- **The program's buffer:** a background never cleared, pixels written between
  draws, a stride with padding, depth cleared alone.
- **Opening fails:** each command refused or unanswered, all contexts taken.
- **Loss in use:** each command refused or unanswered, at the first calls and
  later. The call draws nothing; auto goes on with the CPU's exact picture,
  hardware keeps failing.
- **Owners:** another program's handle, old handles, a program that ends
  without closing, a killed thread.

The desktop tests have a renderer for textured quads with alpha, and a
simulated screen that shows only what was flushed:

- **Taking the screen:** each command refused or unanswered at each step, and
  a renderer that blends wrong, is upside down, ignores the alpha rule or
  draws nothing: the screen is never taken and nothing is left.
- **Two windows:** overlapped, under a menu and a shadow, moved partly off the
  screen, brought to the front, closed. A half-drawn frame is never seen, a
  closed program's slot used again does not show in the old window, and not
  one `TRANSFER_FROM_HOST_3D` is sent.
- **Eight windows at once,** opened and closed four times: no resource and no
  byte more than before.
- **Frames copied:** one read-back a frame, however many draws.
- **The device lost or refusing** while the desktop is drawn.

In QEMU (headless, 2 CPUs):

- **Without virtio-gpu:** boot unchanged.
- **With `virtio-gpu-pci`:** the queue answers in 1.4 ms, with 1280×800 on
  one scanout.
- **With `-vga none -device virtio-vga`:** the desktop and `cube3d` work as
  before on the VGA framebuffer, and the queue answers in 1.8 ms.
- **With `-display egl-headless -device virtio-gpu-gl-pci`, or `-vga none
  -device virtio-vga-gl`:** 3D ready.
  - The probe takes 15–23 ms.
  - The capset is `VIRGL2` v2: GLSL 450, 8 render targets, 16384 textures.
  - The host renderer is llvmpipe.
- **With `virtio-gpu-pci`:** 3D not used (2D only), and the rest is
  unchanged.
- **Resource self-test:** it passes with `virtio-gpu-gl-pci` and with
  `virtio-vga-gl`, three cycles in about 64 ms. The boot then completes as
  before.
- **Boot triangle:** drawn and correct with `virtio-gpu-gl-pci` and with
  `virtio-vga-gl`, in about 90 ms.
- **Boot scene and historical `gpuscene` diagnostic** with `virtio-gpu-gl-pci`,
  on llvmpipe and on D3D12 (NVIDIA): right, in 120-210 ms at boot.
  The protected #425 applet uses CPU fallback for 2D-only or absent devices
  and tests visual equivalence via QEMU screenshots, without device read-back.
- **`gputri`** with `virtio-vga-gl`, driven by injected keys and clicks:
  - the triangle turns in its window; Space removes it and brings it back;
  - closed with Esc and with the close button, and started again. Then
    `gpuinfo` shows no context and no resource alive;
  - two at once, in two shells;
  - its shell ended from System Process Monitor: the window goes, and the
    next `gputri` frees the context left behind;
  - with `virtio-gpu-pci` it says there is no 3D device.
- **The desktop on the device,** with `-vga none -device virtio-vga-gl`, on
  D3D12 (NVIDIA) and on llvmpipe, from screenshots of the VNC screen:
  - two `cube3d` at once, each under and over other windows;
  - on D3D12, one dragged over the other and over two shells, and closed:
    nothing left behind;
  - `cube3d --software` and `gputri` in the same desktop;
  - a shell running `cube3d` ended from System Process Monitor: no context or
    resource of it stays;
  - the device given up while drawing (a test build): the desktop and the
    cube go on with the CPU, on the same screen.
- **With `-vga vmware -device virtio-gpu-gl-pci`:** the desktop stays on the
  VMware card and `cube3d` reports the diagnostic copy.
