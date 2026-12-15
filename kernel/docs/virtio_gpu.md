# virtio-gpu: PCI transport, control queue and VirGL contexts

Status: **#45 and #46 done.**

- **#45:** KOs finds a virtio-gpu in QEMU and starts it. It sets up the
  control queue and gets an answer to a simple query (the display
  information).
- **#46:** with the 3D variant (`virtio-gpu-gl-pci`) it reads the VirGL
  capability set, then creates a 3D context, uses it and destroys it. A
  2D-only virtio-gpu is never taken for a 3D device.

Nothing is drawn through it yet: the screen stays with the existing
VGA/SVGA framebuffer, and the 3D renderer still uses the CPU.

Tracking issue: #43.

Next steps:

| Issue | What it adds |
|---|---|
| #47 | resources, transfers and synchronisation |
| #48 | a first triangle drawn by the device |
| #51 | choosing the device for [`<kos/gfx3d.h>`](gfx3d.md#backends) |

## Files

| File | What |
|---|---|
| `include/drivers/virtio/virtio_pci.hpp`, `src/drivers/virtio/virtio_pci.cpp` | VirtIO 1.0 over PCI and split virtqueues. Generic and testable: it only sees configuration space, registers, memory and a clock |
| `include/drivers/gpu/virtio_gpu_proto.hpp` | the virtio-gpu control protocol used so far |
| `include/drivers/gpu/virgl_probe.hpp`, `src/drivers/gpu/virgl_probe.cpp` | VirGL capsets and contexts. Pure protocol logic behind a `CommandPort` |
| `include/drivers/gpu/virtio_gpu.hpp`, `src/drivers/gpu/virtio_gpu.cpp` | the kernel driver: PCI, mapping, DMA memory, the boot query and 3D probe, context ids, `gpuinfo` |
| `tests/virtio/test_virtio_pci.cpp` | transport host tests against a simulated device |
| `tests/virtio/test_virgl.cpp` | VirGL probe host tests against a simulated control queue |

## QEMU configurations

| Option | Result |
|---|---|
| (none) | `virtio-gpu: none`. Boot is unchanged |
| `-device virtio-gpu-pci` (with the usual `-vga std`) | **supported.** A second display device: the desktop stays on the VGA, and virtio-gpu answers its queue |
| `-vga none -device virtio-vga` | **supported.** The same device with VGA compatibility, as the only display. The desktop keeps using its VGA framebuffer (no scanout is set), and the queue answers |
| `-display egl-headless -device virtio-gpu-gl-pci` | **3D ready.** The 3D variant. It needs QEMU with an OpenGL display (`egl-headless`, or `sdl`/`gtk` with `gl=on`). With `-display none`, QEMU 8.2 refuses the device at start (`failed to open module ... qemu_egl_display`) |
| `-display egl-headless -vga none -device virtio-vga-gl` | **3D ready**, as the only display |

Only modern (VirtIO 1.0) devices are used, PCI ID `1AF4:1050`. virtio-gpu
has no legacy interface.

**VirGL on WSL.** `egl-headless` needs a DRM render node (`/dev/dri/renderD128`).
The user running QEMU must be allowed to open it: it belongs to the group
`render`. Without that, QEMU stops with `egl: no drm render node available`.
Once it can open the node, QEMU 8.2 on this WSL host still renders with
**llvmpipe**. Mesa prints `MESA-LOADER: failed to retrieve device
information`, and the VirGL renderer string reads `LLVMPIPE (...)`: the host
does the 3D work on its CPU. KOs reports exactly that (see below).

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
   [3D capabilities and contexts](#3d-capabilities-and-contexts).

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

Only then does `Ready3d()` hold. #51 maps it to `G3D_STAGE_READY_3D`. A
virtio-gpu that is `Ready()` but not `Ready3d()` is `G3D_STAGE_DISPLAY_ONLY`.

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

KOs never calls it a physical GPU. #53 checks that on the host side.

**Contexts for later steps.** `OpenContext(name, &id)` and `CloseContext(id)`
hand out ids 1..32. Each id is taken under a spinlock before `CTX_CREATE`,
and given back if the device refuses or stops answering. `CloseContext`
sends `CTX_DESTROY` only while the device works: after a reset there is
nothing left to destroy.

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
  virgl caps v2 from VIRGL2: GLSL 450, 8 render targets, 4 samples, tex 16384
  host renderer: "LLVMPIPE (LLVM 20.1.2, 256 bits)" (software on the host CPU)
```

or `3D: no, <reason>`, plus the failed command and its answer.

The first command on a VirGL device takes about 30 ms: QEMU starts its
renderer then. That is well inside the 500 ms limit.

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
| a control command is answered | 500 ms |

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

`cmake --build ~/.cache/kos-system/build --target virtio_tests` runs 73
transport checks and 86 VirGL probe checks, with ASan and UBSan.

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
