# virtio-gpu: PCI transport and control queue

Status: **#45 done.** KOs finds a virtio-gpu in QEMU and starts it, sets up
its control queue and gets an answer to a simple query (the display
information). Nothing is drawn through it yet: the screen stays with the
existing VGA/SVGA framebuffer, and the 3D renderer still uses the CPU.

Tracking issue: #43.

Next steps:

| Issue | What it adds |
|---|---|
| #46 | 3D capabilities and a VirGL context |
| #47 | resources, transfers and synchronisation |
| #48 | a first triangle drawn by the device |
| #51 | choosing the device for [`<kos/gfx3d.h>`](gfx3d.md#backends) |

## Files

| File | What |
|---|---|
| `include/drivers/virtio/virtio_pci.hpp`, `src/drivers/virtio/virtio_pci.cpp` | VirtIO 1.0 over PCI and split virtqueues. Generic and testable: it only sees configuration space, registers, memory and a clock |
| `include/drivers/gpu/virtio_gpu_proto.hpp` | the virtio-gpu control protocol used so far |
| `include/drivers/gpu/virtio_gpu.hpp`, `src/drivers/gpu/virtio_gpu.cpp` | the kernel driver: PCI, mapping, DMA memory, the boot query, `gpuinfo` |
| `tests/virtio/test_virtio_pci.cpp` | host tests against a simulated device |

## QEMU configurations

| Option | Result |
|---|---|
| (none) | `virtio-gpu: none`. Boot is unchanged |
| `-device virtio-gpu-pci` (with the usual `-vga std`) | **supported.** A second display device: the desktop stays on the VGA, and virtio-gpu answers its queue |
| `-vga none -device virtio-vga` | **supported.** The same device with VGA compatibility, as the only display. The desktop keeps using its VGA framebuffer (no scanout is set), and the queue answers |
| `-device virtio-gpu-gl-pci` | the 3D variant, for #46. It needs QEMU with an OpenGL display (`-display egl-headless`, or `sdl`/`gtk` with `gl=on`). With `-display none`, QEMU 8.2 refuses the device at start (`failed to open module ... qemu_egl_display`) |

Only modern (VirtIO 1.0) devices are used, PCI ID `1AF4:1050`. virtio-gpu
has no legacy interface.

**VirGL on WSL.** `egl-headless` needs a DRM render node (`/dev/dri/renderD128`).
The user running QEMU must be allowed to open it: it belongs to the group
`render`. Without that, QEMU stops with `egl: no drm render node available`.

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
   408-byte response go through a second DMA page: the command at 0, the
   response at 2048. The device must answer `OK_DISPLAY_INFO`.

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
- Commands and responses are copied through the DMA page, up to 2 KiB
  each.

## Tests

`cmake --build ~/.cache/kos-system/build --target virtio_tests` runs 73
checks with ASan and UBSan.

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

In QEMU (headless, 2 CPUs):

- **Without virtio-gpu:** boot unchanged.
- **With `virtio-gpu-pci`:** the queue answers in 1.4 ms, with 1280×800 on
  one scanout.
- **With `-vga none -device virtio-vga`:** the desktop and `cube3d` work as
  before on the VGA framebuffer, and the queue answers in 1.8 ms.
