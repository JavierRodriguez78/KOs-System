# Native GPU: the target card and why 3D stays on the CPU (#54)

[virtio-gpu](virtio_gpu.md) draws 3D in QEMU through the host. Booted on a
real PC, KOs has no virtio-gpu, and [gfx3d](gfx3d.md#backends) draws on the
CPU. #54 asked which physical card a native driver should target, and how
it would start, reach memory and get commands. This page is that study.
Its conclusion: **the card is blocked for 3D, and KOs keeps the CPU
renderer when booted natively.** #55 (a first scene on the card) waits on
that. See [the TU116 read-only identification plan (#307)](gpu-nvidia-tu116.md)
for the current physical validation gate.

## Conventional type-1 bridge BAR and ROM exclusions (#300)

The read-only bridge inventory captures conventional BAR0/BAR1 and expansion
ROM BAR (0x38) twice, separately from forwarding windows and bus numbers.
No BAR sizing writes, ROM contents, new mappings or resource authority:
even a stable programmed base with command/ROM decode off has unknown
extent. A 64-bit BAR starting in BAR1, invalid/legacy encodings, unstable
reads, incomplete bridge topology and uncovered non-type-0 headers cannot
supply complete evidence. Same-page or base-within-declared-display-BAR
hits deny root consistency. Other programmed resources remain unresolved,
not absent. Protected gpuinfo reports aggregate counts only; PCIe VF
resources and physical ownership still need separate validation.

## The machine

| | |
|---|---|
| CPU | Intel Core i7-9700F: the `F` means **no integrated graphics** |
| GPU | NVIDIA GeForce GTX 1660 Ti, chip **TU116** (Turing), 6 GB GDDR6 |
| PCI ID | `10DE:2182`, subsystem `103C:8556` (HP), revision A1 |
| VBIOS | 90.16.20.40.d8 |

The card is the only display. When booted natively, KOs draws into the
framebuffer that the card's firmware (VBE/GOP) sets up at boot. That
framebuffer works on any card and needs no driver.

## What 3D on a TU116 needs

Turing has no public programming manual. Everything below is what the open
drivers (nouveau, NVIDIA's open kernel modules, Mesa's NVK) do.

1. **Signed firmware.** The graphics engine's microcontrollers (falcons:
   FECS and GPCCS) only run firmware signed by NVIDIA. Another falcon
   (SEC2) loads it through the Access Control Region (ACR). The files are
   in [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware),
   under `nvidia/tu116/`: `acr`, `gr`, `sec2`, `nvdec` and `gsp`. They are
   binaries: KOs could load them but not build or change them.
2. **Or the GSP.** Turing is the first chip with a GPU System Processor.
   NVIDIA's [open kernel modules](https://github.com/NVIDIA/open-gpu-kernel-modules)
   (MIT/GPLv2, "any Turing or later GPU") start a firmware image of tens of
   megabytes there, which runs NVIDIA's resource manager. The driver then
   talks to it through RPC messages. For TU116, linux-firmware has the
   `booter_load`/`booter_unload` images; the GSP firmware itself
   (`gsp-535.113.01.bin`, `gsp-570.144.bin`) is shared from `tu102/gsp`.
   That replaces chip initialisation with a large, versioned RPC protocol
   that must match the firmware version exactly.
3. **Memory.** GPU page tables (the multi-level format of Pascal and later
   chips), the BAR1/BAR2 windows, instance memory for every channel, and an
   allocator for 6 GB of VRAM.
4. **Commands.** A channel with its GPFIFO, a runlist, and the Turing
   doorbell to wake it. The 3D class is `TURING_A` (C597).
5. **Shaders.** The engine only runs NVIDIA's machine code (SASS), whose
   encoding NVIDIA does not publish. Mesa builds it with a reverse-engineered
   compiler ([NVK](https://docs.mesa3d.org/drivers/nvk.html) supports the
   GTX 16xx). KOs only needs a few fixed shaders (textured, tinted
   triangles), so they could be compiled once on a host with Mesa and
   shipped as binaries. Even so, a new Mesa or a different chip would need
   them compiled again.
6. **Clocks.** Without the GSP the open drivers cannot raise Turing's
   clocks: the card stays at the speed it boots with.

## Why it is blocked

- **Size.** Steps 1 to 4 are what nouveau and the open modules spend tens
  of thousands of lines on, before the first triangle. Step 5 needs Mesa,
  or binaries taken from it.
- **Testing.** QEMU does not emulate any NVIDIA GPU. Every test is a reboot
  of the physical PC. A wrong register write can hang the card until the
  power is cut, and leaves nothing in a log.
- **Return.** In QEMU, [the profile](virtio_gpu.md#host-gpu-or-host-cpu)
  shows that a cube is no faster on this card than on the host's CPU. A
  native driver at boot clocks would mainly help large scenes, and KOs has
  none yet that the CPU renderer cannot draw.

So the card is **not** chosen for a 3D driver now. Booted natively, KOs:

- shows the desktop in the firmware's framebuffer, as it does today;
- draws 3D on the CPU: `gfx3d` in automatic mode finds no ready device and
  says why (`cube3d: renderer CPU (auto: no 3D device)`), and
  `--hardware` fails with the reason, as [#51](gfx3d.md#backends) defines;
- never treats a detected NVIDIA PCI device as a 3D device.

## What would unblock it

Any one of these:

- **A machine with Intel integrated graphics** (Gen9 or later). Intel
  publishes the programming manuals, the chip shares the system's memory,
  and the firmware needed to draw is small. This is the most practical
  first native target.
- **An AMD card.** Public AMDGPU/Mesa references describe the
  supported hardware blocks. Firmware requirements depend on the exact
  ASIC/IP revisions; on applicable generations the PSP validates firmware
  signatures. Do not assume a signature-free initialization path. See
  [Radeon selection and prerequisites (#303)](gpu-amd-selection.md).
- **This card through the GSP**, using NVIDIA's open modules as the
  reference for the RPC protocol, and Mesa for the shaders. This is a
  project of its own, with its own issues: first the card answering and
  its chip ID read through BAR0 (`PMC_BOOT_0`), then the GSP booted, then
  memory, a channel, and a clear.

Each would reopen #55 with a concrete card.

## PCI and MMIO preparation (#300)

The existing boot-time display scan now caches every type-0 PCI display
controller it encounters (up to eight, with an explicit truncation
indicator). The scan checks all 256 buses and avoids descriptor reads for
absent slots. It runs in both console modes. It reads vendor/device,
subsystem vendor/device, revision, BDF, class/interface and command
state, and decodes each of the six memory/I/O BAR slots, including the
upper half of a 64-bit BAR. No native GPU BAR, command register, MMIO or
firmware is written; existing virtual GPU drivers retain their own paths.
A known GPU is not a ready 3D device. The framebuffer and CPU fallback
remain intact.

The verified Ring 3 `gpuinfo` executable receives a bounded cached PCI
inventory with redacted BAR kinds (including unassigned, invalid and
above-4-GiB), not physical addresses, pointers, or a new syscall for
configuration access. It does not expose an MMIO map or device handle.

### Safe aperture contract

`drivers/gpu/native_pci.hpp` separates raw PCI addresses from verified
resource extents. A BAR value alone cannot identify its size. Do not
perform the destructive sizing-by-write sequence on a live GPU driving
the only display, nor infer a size from the gap to another BAR. The
resource authority must confirm the assigned base, extent, exclusivity
and lack of overlap with RAM, the boot framebuffer or other resources.
Until a trusted resource source and platform mapper exist, **no native
GPU MMIO is installed, not even read-only**.

The preparatory mapper contract validates a power-of-two, aligned,
non-wrapping verified memory extent, the register byte range, complete
page boundaries and a page-aligned window limited to 64 KiB. It explicitly
rejects I/O, legacy/invalid/unassigned BARs, unknown extents and any
allocation above 4 GiB. KOs i386 currently uses non-PAE 32-bit physical
page entries; a 64-bit BAR below 4 GiB is addressable, but a high BAR must
wait for a wider physical-address implementation (x86_64 or a separately
validated PAE design). No truncation. For a future approved register
aperture, the adapter must reserve exclusively, check existing mappings
and physical aliases, set supervisor-only/read-only PCD/PWT attributes,
synchronize page tables and TLBs, and transactionally roll back only
leased pages on failure/reset. This contract does not enable DMA, program
the PCI command register, change scanout or touch a hardware register.
The current production path intentionally does not instantiate a page
mapper: a live resource authority and hardware validation remain required.

### Physical host observation (27 December 2026)

Read-only Windows CIM/PnP inventory on the available physical PC confirms
NVIDIA GeForce GTX 1660 Ti, PCI `10de:2182`, subsystem `103c:8556`,
revision `a1`. Its three OS-reported allocated memory ranges are 16,
256 and 32 MiB, all wholly below 4 GiB. These are Windows resource
observations, not verified BAR indices or resource extents supplied to
KOs. No AMD display controller was reported; an AMD test card still
needs to be selected. No firmware, video mode, PCI register or system
setting was changed. Do not hard-code these observations as a KOs
resource authority or claim KOs boot validation from Windows.

The host tests exercise PCI decoding and the abstract exclusive page
mapper (unknown/malformed/overflowing extents, high and low 64-bit BARs,
page rounding, conflicts, partial map rollback, normal release).
The existing Ring 3 GPU target passed on QEMU TCG with 1 and 4 vCPU:
text, tampered/foreign binary denial and graphical CPU fallback (6/6).
In both graphical cases foreign-window access was denied and resources
returned to their original counts. Explicit display-only virtio-gpu
also passed on both CPU counts (2/2); the device was not reported as
3D-ready. The ISO and FAT32 seed built successfully. All tests used
disposable images, not the physical disk. Native KOs boot and safe
physical MMIO reads have **not** been demonstrated; #300 remains
partially validated until these checks can be run on a safe physical
test installation.

## DMA and GPU buffers: preparatory contract (#301)

Native DMA remains **disabled**. The PCI inventory and MMIO planning of
#300 are not evidence of an isolated DMA requester. KOs i386 currently
has no verified IOMMU domain allocator/platform adapter. GPU virtual
address translation alone cannot establish that the PCI requester is
unable to access unrelated host physical memory. Do not enable bus
mastering, use an identity mapping, access GPU registers or allocate
native VRAM on the strength of the simulation.

The new kernel-internal `drivers/gpu/native_dma.hpp` contract keeps
physical pinned RAM, bus-visible spans and device memory (VRAM) distinct.
It can only allocate fresh, zeroed, exclusive kernel-owned RAM through a
trusted adapter. It accepts a unique owner lifetime rather than a PID,
opaque non-recycled buffer handles and typed device access direction.
It initially limits each lease to 1 MiB, each owner to 4 MiB, all owners
to 16 MiB and the broker to 16 leases; allocations are charged on
4 KiB boundaries, while the usable length excludes the rounding padding.
These are conservative development limits, not GPU capacity claims.
The current non-PAE i386 physical allocator must stay below 4 GiB; bus
addresses are independently constrained by the verified requester/domain
limit, with no truncation or assumption that bus = physical.

Admission requires an isolated, verified domain whose bus master is
disabled. Each kernel address lookup/synchronization rechecks that
preparatory authority. Requests for stale or other-owner handles are
denied, and synchronization is constrained to the logical buffer bytes.
The backend must implement correct cache maintenance/coherency and
access direction; no user-supplied physical pointers or direct MMIO are
accepted. A failed atomic map rolls back its pin. On release the adapter
must prove no in-flight access, remove the translation and complete the
required invalidation **before** scrub/unpin. A failed removal or
coherency check quarantines the lease, retaining its quota and RAM;
it is not usable or silently recycled. Revocation of an owner retires
the domain and invalidates every owned lease. Reset of the broker
attempts each case independently; the platform reset must additionally
prevent new admission and retire unused domains as well. If quiescence
cannot be proven, retain the quarantine rather than freeing memory.
Owner lifetime values must never be reused.

The adapter contract is deliberately not a hardware implementation:
it requires a reviewed platform allocator with exclusive physical
reservations and no forbidden aliases, requester/group isolation, IOVA
allocation, invalidation and a fail-closed domain retirement primitive.
On hardware without independently proven isolation do not submit
untrusted work. The broker must be serialized by a future GPU manager,
cannot be called from interrupts, and must outlive all leases (including
quarantines). Queue/fence integration and safe device-loss recovery
belong to #302, after #300 resource authority and #301 isolation have
been physically validated. No production adapter, firmware, new
syscall, Ring 3 DMA access or driver entry point has been introduced.

The native DMA host simulator runs in the existing
`ring3-gpu-bin-test` CI target, under ASan/UBSan, and covers invalid
size/access/address, unverified/active requester rejection, high physical
RAM versus a separately allowed high bus address, stale/foreign owners,
logical sync bounds, separate quotas and slot exhaustion, atomic-map
rollback, domain loss, failed unmap and failed retirement, retained
quarantine and recovery/reuse. It demonstrates the policy and
transaction semantics, **not** real IOMMU enforcement. #301 remains open
for platform-specific isolation and physical evidence; CPU/VBE and
existing virtio paths are unchanged.

Local reference validation (28 December 2026): the normal ISO and FAT32
seed build succeeded; the complete existing GPU binary target ran both
native host simulators and the GPU command tests successfully. QEMU TCG
passed all six existing GPU binary scenarios (text, foreign access denial
and graphical CPU fallback, each at 1 and 4 vCPU), with resources returning
to their initial counts. An independent i386 freestanding compilation
of the broker also succeeded. No physical GPU DMA was attempted.

## Asynchronous native GPU queue and fences (#302)

This is the next preparatory step after #301. It is not a hardware
submission queue and does not change the existing VirGL implementation.
The kernel-internal `drivers/gpu/native_queue.hpp` contract accepts only
typed copy/clear recipes: at most four operations and 256 KiB per batch,
with checked offsets, length and distinct source/destination handles.
It does not accept arbitrary command words, raw DMA addresses, shaders
or user packets. The preparatory RAM contract in #301 is still not
connected to a live platform adapter. A future memory authority must
atomically resolve and retain **all** actual buffer leases, validate
owner lifetime, access direction, exact logical size and absence of
forbidden aliases, synchronize, and issue an opaque permit. The
simulator checks this contract; there is no production authority or
backend and no new system call.

The queue is fixed-size (eight jobs total, two per owner including
uncollected results). Each accepted job has a unique nonzero,
monotonically increasing fence, never reused across a reset. Submit,
inspect, cancel and take-result are separate; an owner cannot inspect,
cancel or collect another owner's fence. A scheduled Tick uses a
trusted monotonic clock and a bounded number of operations: at most
four completion events, at most eight nonblocking abort steps and
one FIFO submission, with immediate return on backend busy. The
production manager must serialize all operations in process context
with interrupts enabled; IRQ handlers may only wake that worker.
Callbacks themselves must be bounded and nonblocking. Nothing waits
for a fence while interrupts are disabled. The host simulator advances
an independent UI heartbeat even during a saturated queue; this is a
bounded-work contract test, not a measured native desktop latency.
For real hardware, coordinate input/frame-budget measurement with the
existing #276 work without coupling to the VirGL implementation. The existing
[latency harness](../../tools/gpu_async_latency.py) fixes the virtual-
GPU comparison limits before measurement (input p95 increase ≤5 ms,
frame time ≤1.25×). Adapt the methodology to the chosen native
backend, alternate workload order and collect a new hardware baseline;
these native limits have not been tested or claimed here.

A job may be queued, running, aborting, quarantined or terminal; every
request has a finite deadline (at most 60 seconds). A queued timeout or
cancel is safe to release immediately. For running work a timeout or
cancel requests nonblocking abort; a completion after that point
does not convert the result back to success. Only a completion with
matching fence and confirmed quiescence, a positively stopped abort
or a positively stopped reset allows the retained buffer permit to be
released. Duplicate, unknown, premature and old fences do not release
any unrelated work. Owner exit closes new admission, drops queued and
terminal work and cancels in-flight work, with leases retained until
there is proof that the device cannot access them.

Loss of isolation or invalid authority before submission denies the
work; loss while running initiates abort. If abort fails or exceeds
the one-second grace period, a device-loss event arrives, or submission
returns uncertain device loss, admission stops and all possibly
submitted work is quarantined. No retained permit is reused or freed
on uncertain stop. Recovery is an explicit single nonblocking reset
step; pending/failed resets retain quarantine, and confirmed
quiescence releases buffers with a device-lost result. A new job
still needs independently verified authority, not merely a successful
reset. The queue/manager must outlive all such leases. No PCI bus
mastering, MMIO write, physical GPU work or firmware is enabled.

The host simulator is part of the existing `ring3-gpu-bin-test` CI
target under ASan/UBSan. It checks malformed/oversized recipes, actual
buffer bounds and direction, foreign owners, per-owner/global queue
capacity, FIFO, bounded polling and UI heartbeat, busy/rejected
submission, stale and late fences, timeout/cancel, failed abort,
owner exit, loss of authority/device, uncertain submission, pending
and failed reset, quarantine, and safe reuse. It tracks retained
permits and asserts that none is released while simulated device work
is still in flight.

The #302 simulated-backend acceptance now also has an actual KOs
graphical service-loop fixture. Build with
`-DKOS_NATIVE_QUEUE_DESKTOP_TEST=ON` and run the
`native-queue-desktop-test` target (1 and 4 vCPU). The shared
`ring3-probes` CI profile uses the same target; the scenario inserts
an exact `QUEUE302` marker in `/etc/GPUQ302.TST` on its disposable
FAT32 disk. Other probe boots do not admit the test; production builds
compile out the fixture and the normal image guard rejects its symbols.
The real desktop's serialized scheduled Tick steps the same Queue
with a synthetic bounded authority/backend, checking IF and IRQ depth,
a maximum of four completion events, one submission and eight abort
steps per Tick. Eight jobs stay queued with backend Busy while a
protected Ring 3 CPU-rendered triangle opens, disappears and reappears
on keyboard input, and closes; QMP verifies the actual window and
pixels, then checks the terminal accepts gpuinfo after recovery.
Separate service ticks test delayed completion, pending/confirmed
abort, device loss with retained quarantine, pending/confirmed reset,
and a completion after a real kernel-clock deadline. All permits are
released only on proven simulated quiescence. It does not expose
a syscall, use PCI/MMIO, allocate DMA memory, or mutate physical GPU
state. It is not a native hardware performance measurement.

Local validation (29 December 2026): private fixture 2/2 (1 and
4 vCPU), then the exact shared `ring3-probes` CI profile with the
scratch marker 2/2; KCC graphical probe without marker passed.
The normal-image symbol guard passed, the normal GPU binary matrix
passed 6/6 at 1/4 vCPU and existing host regressions passed.
CI shard/image receipt unit tests passed 12+17 cases. These are local
results, not a claim about a new hosted run.

This is the simulated acceptance of #302. A production memory
authority and hardware submission manager must satisfy the same
obligations in #301, #305 and #309, based on the verified #300
resource authority. Do not treat simulator completion as native
GPU acceleration or as permission to enable bus mastering.

Local reference validation (28 December 2026): normal ISO/FAT32 build,
i386 freestanding compilation, native PCI/DMA/queue host simulators and
GPU command/compute tests passed. The complete GPU binary target ran
six QEMU TCG scenarios (text, foreign access denial and graphical CPU
fallback at 1 and 4 vCPU), all passed and returned GPU resource counts
to baseline. These guest tests cover existing paths, not native
submission hardware. No physical GPU execution was attempted.

Integration after #571 and #570: normal build and host simulators
passed again. The first attempt of the existing 4-vCPU graphics probe
missed the actual success marker when a concurrent `UI: window closed`
log record split `gputri: closed cleanly`. The test now accepts only
the complete Ring 3 success record, optionally reconstructing the
single observed UI interruption; incomplete and error records remain
rejected. Three host parser regressions and targeted graphical reruns
at 1 and 4 vCPU passed, with all original visual, access and resource
assertions unchanged. Text and foreign-access scenarios passed at
both CPU counts on the integrated tree.

## Backend integration diagnostics (#311)

The verified Ring 3 `gpuinfo` report now includes a nominal 1x1 gfx3d
selection probe using the actual library selector, without opening a
context. It reports automatic, software and mandatory hardware modes,
the automatic selection reason, device name, maximum target side and
capability bits. A ready virtual renderer is labelled VirGL, not native
physical hardware. The probe is advisory for new contexts; a larger
target, a failed open or device loss may still change the result.
Existing resource and work counters continue to describe VirtIO only.

AMD (1002) and NVIDIA (10de) entries in the cached PCI inventory are
labelled inventory-only with the driver not started and native counters
unavailable. The vendor ID does not imply a supported model, a working
GPU backend or verified dedicated memory. No native driver is registered,
and no register, firmware, DMA, VRAM address or user grant is added.
The ABI and existing CPU/VBE and VirGL paths remain unchanged.

This is preparatory integration, not the native acceptance of #311.
Each manufacturer independently needs physical scene, owner/context,
fence/readback, loss/recovery and bounded memory evidence (#306, #310)
before its driver can be exposed through the existing gfx3d contract.
Actual backend selection and lifetime must be tied to the same validated
device, not inferred from PCI enumeration. Native scanout remains out of
scope until independently demonstrated.

## Firmware RAM exclusion in the actual kernel (#300 follow-up)

The real i386 physical allocator now consumes the bootloader's memory
map, based on the [Multiboot1 specification](https://www.gnu.org/software/grub/manual/multiboot/multiboot.html)
and [Multiboot2 specification](https://www.gnu.org/software/grub/manual/multiboot2/multiboot.html).
Previously PMM treated the entire legacy size as contiguous RAM. The
bounded parser reads MB1 variable-size records or MB2 aligned tags,
checks lengths, arithmetic and record count, and copies the entries at
boot. An advertised malformed map stops boot rather than allocating
unknown memory. If no map is supplied, legacy RAM-limit behavior is
retained for compatibility but native MMIO is explicitly unavailable.

The allocator's existing address-space cap remains unchanged. Within
that cap only complete pages described as available RAM are eligible,
and any overlapping nonavailable region wins, independent of record
order. Gaps, low BIOS memory, kernel image, boot info/map/module
ranges and the firmware framebuffer are excluded. The immutable
eligibility bitmap prevents FreeFrame from returning reserved pages
to the free pool. The boot probes check low/kernel frame rejection,
normal allocation/release and actual firmware-RAM membership.
This does not widen physical addresses, change the kernel heap ABI,
change any PCI register or enable DMA.

The verified Ring 3 gpuinfo command reports whether a firmware RAM map
exists and counts assigned, addressable memory BAR **base pages** that
overlap firmware RAM. A missing map or high BAR is unknown; no overlap
is not an extent, not proof of MMIO ownership, and not a mapping grant.
The conflict test also refuses invalid ranges and regards overlapping
available/reserved descriptions as RAM conflicts. It does not expose
physical addresses or firmware contents. No live GPU is read or
initialized.

Host regression exercises MB1/MB2 parsing, holes, partial and
overlapping records, invalid lengths/strides, missing/duplicate/end
tags, modules and 32-bit physical bounds. The normal GPU binary probe
requires an actual GRUB map in both text and graphical boots; the
paging probe additionally exercises the actual PMM. This advances
#300 from a mapping contract to a real prerequisite in the allocator.
The next step still requires a trusted PCI extent authority, a checked
exclusive kernel mapping API and bounded cross-CPU TLB invalidation;
existing generic map/unmap calls must not silently overwrite PTEs or
free live aliases. Only an authorized recoverable physical bench can
complete the native acceptance.

## Real exclusive boot MMIO window (#300 follow-up)

The i386 paging implementation now reserves a dedicated supervisor
page table in the 0x15400000 PDE, with one maximum 64 KiB boot-only
lease. The checked kernel adapter in `drivers/gpu/native_mmio.hpp`
uses the existing BAR extent/offset planner and the actual
`Paging::OpenBootMmio` implementation, not a simulator. It requires a
separately verified resource extent, non-prefetchable memory BAR,
firmware RAM exclusion for the **whole** extent, no overlap with the
firmware framebuffer, no alias in any present kernel page table, and
an empty dedicated page table. It rejects address wrap, high resources,
unknown RAM provenance, private address spaces and duplicate leases.

Successful acquisition installs only the planned pages, with Present,
PCD and PWT, no RW/User bits, and requires CR0.WP. A monotonically
increasing token identifies the lease. Generic map/remap/unmap cannot
change the reserved virtual PDE, and generic mappings cannot create
aliases of any part of the leased resource. Other address spaces
cannot be created while the lease is active. Release first checks that
all expected PTEs still belong to the lease, then removes only those
pages and invalidates their local TLB entries. The permanent page
table is retained (no freeing of page table memory under a live alias).

This first implementation is deliberately **before SMP only**.
`StartAps` seals the window permanently before installing per-CPU
segments or starting an AP, and refuses to proceed if a lease is still
active. New leases on the BSP after that point are also refused, even
on a one-CPU machine. Therefore no AP can have cached a stale MMIO
translation; there is no reliance on the existing lazy TLB generation
mechanism for revocation. A runtime mapper will still require bounded,
acknowledged cross-CPU TLB invalidation and a lifetime protocol before
it can safely support live drivers. This code does not implement that
runtime protocol.

The actual page-table boot probe uses a synthetic non-RAM high
physical range on the disposable QEMU guest. It never dereferences
a mapped address. It checks refusal for unknown/prefetchable BARs,
RAM overlap, an alias elsewhere in the full extent, simultaneous
acquisition and address-space creation. It tests a two-page lease,
actual PTE flags/effective permissions, protected generic operations,
stale tokens, exact unmap and unchanged frame count; the SMP
probe verifies the window is sealed at 1 and 4 CPUs. These are real
kernel page tables, not simulated PTEs, but not a physical GPU access.
No production caller currently supplies verified PCI extent authority;
no actual register read, firmware, DMA or GPU initialization occurs.


### Acknowledged MMIO-window TLB invalidation

A dedicated DPL0 local-APIC vector (0x42) now invalidates an aligned
subrange of the reserved 64 KiB MMIO window on every online CPU.
The BSP must call it from an interrupt-enabled thread, without scheduler,
paging or device locks, after startup has brought every detected CPU
online. It publishes an immutable range and a monotonic request epoch;
each remote interrupt performs the actual INVLPG instructions and
release-publishes its own epoch. The BSP verifies all target epochs
with acquire loads, without scheduling or waiting on a lock. A bounded
ICR wait refuses to overwrite a busy APIC ICR. A bounded acknowledgment
wait reports the responding CPU mask, and any delivery failure or
timeout permanently denies further requests until reboot (late IPIs
cannot authorize freeing or reusing the resource). The one-CPU path
performs the same local invalidation without a remote APIC.

The SMP boot probe uses the empty, sealed MMIO window, not real GPU
memory: it exercises actual IPI/INVLPG/acknowledgment on 1 and 4 CPUs,
rejects invalid ranges and IRQ-off callers, and on 4 CPUs suppresses
one acknowledgment to verify bounded failure and permanent refusal.
The IPI mechanism is a synchronization primitive only; the boot mapper
remains sealed. The runtime lease below composes it with resource
lifetime and quarantine handling. Device access and DMA remain disabled;
resources must stay reserved and clients excluded until successful
invalidation, and failure must retain the resource.


### Runtime window lease and quarantine

The boot API remains permanently sealed after startup. A separate
kernel-only runtime lease now reserves the same permanent supervisor
page table, using the acknowledged TLB protocol above. It admits only
an independently certified, non-prefetchable resource within the
i386 address limit, with firmware-RAM/framebuffer exclusion and no
aliases in the kernel or *any* registered private page directory.
Every registered directory must share the reserved supervisor PDE;
a new isolated directory inherits it without user access. Generic
mapping, remapping and unmapping cannot change this PDE or introduce
another mapping of the entire reserved physical resource.

Acquisition reserves the complete extent, installs exact read-only
PCD/PWT PTEs and releases the paging lock before waiting for remote
acknowledgments. It exposes a monotonic lease token only after success.
Up to eight unique explicit pin tickets permit only the requested byte
subranges, not padding or the rest of the BAR. A trusted BSP caller must
return a ticket after its final access and never retain the address
after unpinning. Close refuses while any ticket is outstanding;
otherwise it clears only its PTEs, obtains all-CPU acknowledgment and
releases the extent. On acquisition or revocation synchronization failure
it clears its PTEs, invalidates locally and permanently quarantines the
whole extent; even delayed acknowledgments cannot make it reusable.
No new lease, ticket or generic alias can reach a quarantined extent.

The SMP probe creates and removes real runtime PTEs at a synthetic
non-RAM range, checks existing and newly created protected directories,
private alias denial, byte bounds, pin exhaustion, stale tickets,
revocation and reuse. On four CPUs it withholds an acknowledgment
during close; an additional two-CPU probe (KOS_QEMU_CPUS=2) withholds one
during acquisition before any token escapes. Both verify the exact
acknowledgment mask, the cleared PTEs and retained physical quarantine. No byte is read or written
at the fake MMIO addresses. Production GPU drivers still have no
independent assigned-extent authority and no production mapping caller.
No GPU registers, BAR probing writes, bus mastering, firmware or DMA
are enabled by this step.

### Read-only PCI Enhanced Allocation evidence (#300)

The conventional PCI capability walker now collects the optional
Enhanced Allocation (EA, capability 0x14) descriptor from the cached
type-0 display inventory. PCI-SIG describes EA as an optional way for
functions to describe fixed resource ranges
([EA ECN](https://pcisig.com/PCIConventional/ECN/Base/EnhancedAllocationforMemoryandIOResources)).
Field semantics are cross-checked against the public PCI register
definitions and [Linux PCI implementation](https://kernel.googlesource.com/pub/scm/linux/kernel/git/stable/linux/+/refs/heads/linux-6.18.y/drivers/pci/pci.c);
KOs uses its own bounded parser, not Linux driver code.

The walker reads aligned DWORDs only in the 256-byte conventional
configuration space, bounds the list by physical offsets, detects
cycles/duplicate capabilities and rejects oversized/truncated entries,
reserved bits, duplicate BAR equivalents and overlapping BAR
declarations on the same endpoint. It never writes BARs or the
command register. The candidate gate requires enabled, fixed
(non-writable), primary non-prefetch memory with an exact matching
assigned type-0 BAR, a page-sized or larger power-of-two extent,
alignment and the entire extent below 4 GiB. Unknown or invalid
properties are not interpreted as memory authority. The diagnostic
reports absence, malformed lists, candidate count and BAR0 disposition
plus firmware-RAM exclusion on full candidate extents; no raw MMIO
address or new user privilege is exposed. Device identity is checked
again after parsing.

**EA is not the independent platform authority.** Most legacy or
modern devices need not implement it; PCI bus addresses need not be
CPU physical addresses. An EA declaration, a matching BAR and a
non-RAM extent do not establish host-bridge translation, forwarding,
exclusive resource ownership or exclusion of aliases from other
functions. The new evidence type cannot issue a verified Resource;
all callers remain denied native mapping without a separately
validated platform allocator/routing authority. Resizable BAR sizes
alone are also insufficient. No PCI configuration data writes, native
register reads, DMA, firmware or mode changes are performed.

Local hardware-independent evidence (29 December 2026): host ASan/UBSan
positive and negative fixtures cover 32/64-bit declarations, an
unordered conventional list, a full 48-header chain, cycles/duplicate
EA/duplicate BARs, truncated and overlapping entries, field overflow,
unsupported/writable/disabled entries and denial of a mapping without
verified authority. In a real QEMU display-only VirtIO scenario the
emulated display function exposes six conventional capabilities but
no EA; the other display function exposes none. gpuinfo explicitly
reports both as `PCI EA=absent` and `not authority`, with zero
candidates, and CPU-rendered Ring 3 window lifecycle/foreign-handle
denial pass without any resource leak. No NVIDIA/AMD physical EA
presence has been established.
The normal GPU binary matrix also passed 6/6 in QEMU TCG at 1 and
4 vCPU (text, foreign denial and graphics), with host PCI, DMA, queue,
scene and command regressions passing. Including display-only, this
is 7/7 local guest scenarios.

### Conventional PCI bridge forwarding evidence (#300)

The read-only display walk now also captures positive-decode type-1 PCI
bridges (up to 64) using aligned conventional configuration registers:
primary/secondary/subordinate bus numbers, memory command, bridge reset
state, and the 32-bit non-prefetchable / 32- or 64-bit prefetchable
base/limit pairs. The register layout can be cross-checked against the
[Linux v6.18 PCI register definitions](https://github.com/torvalds/linux/blob/v6.18/include/uapi/linux/pci_regs.h),
type-1 header. Base/limit windows are inclusive, 1 MiB-granular bus
addresses; no BAR sizing or device-register writes are performed.

The bounded evidence table rejects incomplete/truncated capture, mismatched
type/primary bus, duplicate BDF/secondary bus, backward numbering,
subordinate ranges protruding from their parent, and overlapping unrelated
bus ranges. It checks every upstream forwarding window, command memory
enable, overflow, the i386 4 GiB limit and contradictory enabled windows
on non-path bridges, including every bridge for a root-bus requester.
If the requested interval also intersects the opposite (prefetch or
non-prefetch) memory window on a path bridge, coverage is refused rather
than inferring decode precedence. The same check applies to BAR0-page
diagnostics and whole BAR/root translation; root-unverified is never
reported as a successful translation through conflicting active windows.
No inference is made from disabled windows, subtractive
decode, legacy VGA forwarding, unknown roots, missing ancestors or an
inconsistent snapshot. Neither a route through bus 0 nor a covered interval
is a proof of CPU address translation, device ownership, BAR size,
host-bridge aperture, isolation or absence of all aliases.

`gpuinfo` reports cached route state, hop count and the BAR0 base-page
classification; no raw addresses or new user ABI. Evaluation occurs once
after boot enumeration. The existing bounded report may mark additional
diagnostics truncated on systems with many display controllers. The host contract accepts an entire proposed
interval for checking, but the live inventory reports only the known base
page; an independently authorized extent remains required. A forwarding
match never sets `Resource.verified` or authorizes MMIO/DMA. Nonzero PCI
roots and firmware host resources require independent platform evidence.

Host checks run in the existing `ring3-gpu-bin-test` target. The optional
`native-pci-bridge-test` target uses a real QEMU standard PCI bridge with a
secondary display controller behind it, at 1 and 4 vCPU, isolated scratch
disk. It checks root vs routed evidence and preserves normal protected text
GPU commands; it is not native physical GPU validation.

Local validation (29 December 2026 on base 05e710aa): normal i386 ISO
and FAT32 build passed; bridge host tests passed with ASan/UBSan and
again in the integrated target. The six normal Ring 3 GPU scenarios
(text, foreign ELF denial, graphics at 1/4 vCPU) passed, as did the
two real emulated-bridge text scenarios. On both virtual CPU counts
the root display reports `root-unverified` and the secondary display
behind bus 1 reports `routed hops=1 BAR0-page=covered; not authority`.
No physical hardware configuration change or activation was performed.

Combined validation after integrating both evidence paths and main
`99126b61` (29 December 2026): normal ISO/FAT32 built; both PCI host
tests passed ASan/UBSan and the integrated host suite. Five normal GPU
scenarios passed on the first attempt; the 4-vCPU graphics case timed
out while waiting for the first triangle window to close during a
concurrent build. Its isolated rerun passed, without changing code,
timeouts or acceptance criteria. Both secondary PCI bridge scenarios
(1/4 vCPU) and the display-only EA scenario (1 vCPU) also passed:
9/9 distinct guest scenarios. These are QEMU tests, not evidence of
physical MMIO authority or native DMA isolation.

### IOMMU firmware discovery, not isolation (#301)

Native DMA remains disabled. At boot, on the BSP before scheduling starts,
KOs now examines the ACPI RSDP supplied in the Multiboot2 handoff (tags
14/15), validates the RSDT/XSDT and copies only ACPI DMAR/IVRS evidence.
Multiboot1 or no ACPI handoff is reported as unavailable; it does not mean
the machine lacks an IOMMU. The formats are described in the
[ACPI specification, section 5](https://uefi.org/specs/ACPI/6.6/05_ACPI_Software_Programming_Model.html),
[Intel VT-d architecture specification, chapter 8](https://cdrdv2-public.intel.com/831418/vt-directed-io-spec.pdf)
and [AMD IOMMU specification, section 5.2](https://www.amd.com/content/dam/amd/en/documents/processor-tech-docs/specifications/48882_IOMMU.pdf).
The implementation is original and parses copied bytes, never AML.

The bounded reader requires the complete requested byte range to lie
inside an explicitly described ACPI reclaimable/NVS firmware region,
with no contradictory map entry. Unknown reserved holes, available RAM,
addresses above 4 GiB, aliases and unverified mappings are refused.
Boot-only temporary supervisor mappings are removed after the copy;
the address of a declared IOMMU register block is never dereferenced.
No BIOS scan, PCI configuration changes, firmware AML evaluation, bus
mastering, translation-table setup or IOMMU register writes are performed.

The parser checks checksums and table bounds, limits the root to 128
entries and each table to 64 KiB, rejects duplicate root pointers and
duplicate DMAR/IVRS tables, validates record framing, counts Intel DRHD
units and RMRR declarations, and counts AMD IVHD/IVMD block envelopes.
Intel device scope lengths and PCI path pairs are bounded; AMD device
entries, aliases and scope semantics are intentionally not interpreted.
Unknown records remain uninterpreted. A refused entry makes discovery
incomplete, not a claim of absent hardware. The evidence is diagnostic
only: even a valid table cannot prove requester routing, a usable
remapping unit, exclusive ownership, reserved-memory policy or verified
isolation. Neither the parser nor its boot adapter constructs a DMA domain.
The serial boot summary and protected `gpuinfo` report the state and
advertised unit counts without exposing physical addresses. Current
DMA broker admission remains unchanged, fail closed without independently
verified platform isolation.

The host sanitizer test covers old and new loader handoffs, valid DMAR
and IVRS fixtures, absent tables, malformed tags/checksums/record sizes,
duplicate pointers, inaccessible and above-4GiB pointers, explicit ACPI
range admission and conflicting ranges. It verifies all reads through
the bounded table reader and that no declared unit MMIO address is read.
The existing GPU binary matrix also exercises the protected diagnostic
and checks that it reports native DMA disabled at boot and in Ring 3.

Local evidence (29 December 2026): ASan/UBSan host test passed. The
optional `native-iommu-firmware-test` target additionally boots two
isolated QEMU q35 BIOS fixtures (no disks and no networking), with
`intel-iommu` and `amd-iommu`. It snapshots only the generated ACPI
table bytes from virtual guest RAM and decodes them with the same
host parser. Both real emulated firmware tables passed: DMAR one
Intel unit and IVRS one AMD unit; no remapping register access. Normal
KOs ISO/FAT32 and all six protected GPU regression cases (text, foreign
denial and graphics at 1/4 vCPU) passed. The observed legacy text
boot reports missing ACPI handoff; the graphical Multiboot2 boot
reports an inaccessible root table rather than guessing that its
reserved memory is safe to read. Both stay fail closed. These normal
boots do not establish native IOMMU availability or active isolation;
the positive QEMU table test is explicitly a host snapshot.
The added serial and protected `gpuinfo` diagnostic assertions were
also exercised in targeted runs (graphics 1 vCPU and text 4 vCPU),
both passed without changing the existing timeout or resource limits.

### Intel DMAR requester and reserved-memory evidence (#301)

Retain one bounded, validated DMAR table snapshot during the existing
boot-only ACPI discovery; firmware pointers are never retained. After the
read-only PCI display/bridge inventory, evaluate each cached display
requester against the copied declarations. This is segment-zero only,
following the [Intel VT-d specification, chapter 8](https://cdrdv2-public.intel.com/831418/vt-directed-io-spec.pdf):
endpoint scopes follow the device/function path across captured secondary
buses; sub-hierarchy scopes cover downstream endpoints. Explicit matching
DRHDs precede a unique INCLUDE_PCI_ALL unit. Duplicate descriptions,
multiple matching explicit units or multiple catch-all units are
ambiguous; incomplete topology, unresolved paths, unsupported scopes or
malformed records do not produce a match. The existing conventional
PCI inventory cannot establish alternate roots or nonzero segments.

For matching RMRR declarations, count aligned inclusive reserved regions
and separately count regions extending outside the i386 address limit.
No range is mapped, exposed to Ring 3 or presumed to be legitimate RAM
or safe to identity-map. The cached protected gpuinfo line reports only
requester disposition and counts, including unavailable or unsupported.
AMD IVRS device-entry and alias resolution is described separately below.
Even a unique explicit or catch-all match does not establish actual
requester-ID aliases, PCIe ACS, firmware ownership, protected page tables,
IOMMU state or a DMA isolation group. No register reads/writes, device
activation, bus mastering, new user ABI or DMA permits are introduced.

Host tests cover exact and mismatched functions, nested bridges,
sub-hierarchy, include-all priority, duplicate units, nonzero segments,
RMRR matches and nonmatches, above-4GiB declarations, unknown paths,
bad topology, checksum failures and incomplete or mixed firmware.

Local validation on #599 head cf226039 (29 December 2026): host
ASan/UBSan and normal i386 ISO/FAT32 passed. All six protected GPU
regressions passed (text, foreign denial and graphics at 1/4 vCPU);
protected gpuinfo requester diagnostics were asserted. Both emulated
Intel/AMD firmware table snapshots and both standard PCI bridge fixtures
(1/4 vCPU) passed: 10/10 guest scenarios. Positive routing classifications
are synthetic host topology fixtures, not a native GPU or IOMMU domain.

### AMD IVRS requester and reserved-memory evidence (#301)

Retain one bounded IVRS snapshot from the same boot-only discovery
path, independently of DMAR. Segment-zero display requester IDs come
from the read-only, cached PCI BDF and its validated bridge topology.
The original parser uses the public
[AMD IOMMU specification 48882, section 5.2](https://www.amd.com/content/dam/amd/en/documents/processor-tech-docs/specifications/48882_IOMMU.pdf)
and checks field layouts against the
[Linux v6.18 ACPI definitions](https://github.com/torvalds/linux/blob/v6.18/include/acpi/actbl2.h).
It does not reuse Linux driver code.

Decode bounded IVHD 0x10/0x11/0x40 blocks and fixed-size select, range,
all-device, extended select/range and alias entries. Explicit coverage
takes precedence over a unique all-device declaration. An alias is
reported only if its declared target has a direct/all match in the
same unit; chains, self-aliases, duplicate unit representations,
overlapping matches, malformed ranges and unknown entry formats
remain incomplete or ambiguous. Special interrupt-device identities
matching the same requester are ambiguous. The incoming-alias count
is the number of matching alias declarations, not the number of
devices or a proven isolation group. Alternate PCI segments and
ACPI HID identities are not resolved.

For IVMD blocks of types 0x20/0x21/0x22, count aligned, non-overflowing
declared regions matching the requester or its declared alias,
including regions outside the i386 address limit. No address, alias
ID or DTE is exposed to Ring 3, and no firmware memory is mapped
because of an IVMD declaration. The protected gpuinfo line reports
only disposition and counts. No remapping registers, device tables,
page tables, enable bits or bus-master state are accessed or changed.
Firmware evidence is not DMA isolation authority.

Host ASan/UBSan tests cover direct and ranged entries, alias and
alias range, incoming alias declarations, cross-unit and chained
aliases, competing units, duplicate formats, malformed entries,
unsupported types, nonzero segments, IVMD matches and nonmatches,
zero length/overflow/above-4GiB ranges and incomplete topology.
The QEMU BIOS fixture correlates the actual injected VGA's virtual
PCI BDF returned by QMP with the copied IVRS bytes: it reports an
explicit requester match and zero IVMD declarations, without
touching device registers or enabling DMA. This is emulated
firmware evidence, not physical AMD compatibility.

Local validation (29 December 2026 on #599 head cf226039): normal
ISO/FAT32, host ASan/UBSan, all six protected GPU regressions (1/4
vCPU with the AMD diagnostic asserted), both Intel/AMD ACPI snapshots
and both bridge fixtures passed: 10/10 guest scenarios. The AMD
snapshot additionally matched the real emulated VGA requester.

### Root bridge resource-template translation evidence (#300)

The new bounded decoder consumes a resource-template buffer from an
already identified PCI root bridge. It does not evaluate AML, discover
a root in DSDT/SSDT, or infer root ownership from byte patterns. It follows
the [ACPI 6.6 device configuration resource descriptors](https://uefi.org/specs/ACPI/6.6/06_Device_Configuration.html)
(section 6.4.3.5) and supports a deliberately small subset: fixed,
positive-decode Word/DWord/QWord address descriptors, exact range lengths,
zero granularity, nonnegative translation offsets that fit the descriptor
width, one bus-number range matching the declared root bus, and ordinary
untranslated port-I/O ranges. The parser validates the end tag and checksum
when supplied, bounds the complete template and descriptor/window counts,
and rejects malformed lengths, arithmetic overflow and missing termination.
Unknown descriptors, translated/sparse I/O, dependent resources, optional
ResourceSource, and extended-address attributes are incomplete rather than
guessed. Legacy producer/consumer fields cannot establish forwarding
authority; any consumed/uncertain range is excluded. No cache or access
policy is set from the descriptor.

Memory windows record separate inclusive secondary-bus and primary CPU
ranges, read/write and prefetch attributes. Bus overlap, CPU aliasing or
multiple bus ranges make the template ambiguous. Queries require coverage
of the full range in a single window, compatible attributes and explicit
segment/root identity and address limit; never join windows or truncate high
addresses. For the existing segment-zero/bus-zero conventional inventory,
a second query composes this evidence with all forwarding/ancestry checks
in the existing PCI bridge table, still enforcing its i386 address limit.
No result converts to verified MMIO authority; a future trusted AML or
firmware resource provider must identify the root and return its actual
_CRS, and separate arbitration, RAM/ECAM exclusions and ownership must
be proven before native mapping. Neither a real resource provider nor
native DMA/MMIO is activated here.

Host coverage in the existing native PCI bridge test includes Word/DWord/
QWord framing, translated and above-4GiB ranges, precise bounds, root/bus
mismatch, cache/access attributes, fragmented windows, overlapping bus or
CPU ranges, malformed/checksummed/truncated templates, capacity limits,
unsupported descriptors and 10,000 deterministic malformed-input cases.
The composed route test covers a nested bridge, direct root bus, missing
parent, competing sibling, partial root/window coverage and wrong segment.
ASan/UBSan and freestanding header syntax checks with -m32/-m64 passed
against main 0794ca30 on 30 December 2026. All positive resource templates
are synthetic host fixtures, not a physical or emulated AML evaluation.

The normal i386 ISO/FAT32 build and check-arch passed (ELF32 Intel
80386 kernel and user executable). The integrated host parser tests,
six protected GPU regressions and two actual virtual PCI bridge
scenarios passed (8/8 at one and four vCPUs). The bridge fixture
continues to report root authority unverified; the parser is exercised
with explicit host templates, not claimed as live firmware discovery.

Revalidation (31 December 2026, merged main `75aa4c98`):
ASan/UBSan root resource and bridge host tests, -m32/-m64 freestanding
header syntax, i386 ISO/FAT32 and ELF32 check, six protected GPU QEMU
scenarios and both bridge fixture scenarios (8/8, 1/4 vCPU) all passed.
The root remains unverified and native authority denied in QEMU.
### DMA domain incarnation and retained-work revocation (#301)

Each verified domain must carry a nonzero, never-reused incarnation for its
owner lifetime. Resetting or rebinding the same PCI requester creates a
different incarnation, even when readiness and address limits are unchanged.
The broker records the original incarnation with every pin/translation,
checks all leases of the same owner before publishing addresses or
synchronizing, and rechecks around adapter operations. A lost, replaced or
narrowed domain quarantines all of that owner's leases; unrelated owners'
leases are not invalidated. A new domain cannot inherit old mappings or
handles. Removal receives the original incarnation and must prove
quiescence and invalidation before scrubbing and unpinning; if it cannot,
the pin stays charged. Retirement covers all incarnations of the lifetime.
The future kernel adapter must enforce these checks atomically with the
operation and serialize domain changes, submissions and address use.

The host-only channel composition also binds retained queue permits to
the domain incarnation and revalidates the buffers. Queued stale work is
denied before submission. Running stale work aborts, never reports a
successful fence, and retains memory until positive quiescence. The
queue revalidates the permit also after a matching completion, so a
domain change discovered inside Poll cannot publish success. A positive
completion still proves quiescence and safely permits releasing the
retained reference; quarantined leases remain charged until safe removal.

Host ASan/UBSan tests cover zero incarnation, replacement before allocation,
after pin, after map and during synchronization, old-epoch removal,
unrelated owners, narrowing the bus limit, revoked lifetimes, and queued
and running retained work. DMA, queue and channel host test executables
passed against main 4e66b51f on 30 December 2026. Both headers passed
freestanding syntax checks with -m32 and -m64. This is not a functioning
x64 kernel or a real hardware domain: the i386 physical RAM limit remains
4 GiB; no hardware page-table programming, PCI bus mastering, native DMA,
or new Ring 3 privileges are introduced.

The normal i386 ISO/FAT32 image built successfully. All six protected
GPU binary regressions passed (text, foreign denial and graphics at
1/4 vCPU), including the host DMA/channel/queue tests and both Intel and
AMD requester firmware tests in the same target. No native physical
GPU or DMA was enabled by these tests.

Revalidation (31 December 2026, merged main ffb1da04): 3/3 ASan/UBSan
host executables, both freestanding header profiles, i386 ISO/FAT32
and ELF32 architecture check, and 6/6 protected QEMU GPU scenarios
(1/4 vCPU) passed. The bounded scalar CPU compute check passed as well.
Native DMA remains disabled.

Review correction (31 December 2026): a synthetic authority transition during
Poll previously returned Complete even after revocation. The host regression
now returns Failed, with the retained permit released only after the backend's
positive completion proof; no native DMA has been enabled. On main
9b83b12c, three ASan/UBSan host suites, freestanding -m32/-m64 headers,
i386 ISO/FAT32 and ELF32 check, protected GPU 6/6 and presentation 8/8
(1/4 vCPU) passed. The graphical fixture no longer sends an extra Enter
during startup and requires the exact ordinary-user prompt, tab and cursor
in one frame. After integrating main dcbcc34c (including the journal
change and #635), rebuilt i386 and passed presentation text once and
gui-user twice at 4 vCPU. No timeouts or permission checks were weakened.

### ACPI MCFG / ECAM exclusions (#300)

The existing boot-only ACPI reader now separately discovers MCFG. The
decoder uses the public
[PCI-SIG multiple-base-address ECN](https://pcisig.com/PCIFirmware/ECN/Firmware/EnablingMultipleBaseAddressesperPCISegmentGroup)
and the [Linux PCI host bridge documentation](https://docs.kernel.org/PCI/acpi-info.html)
to distinguish the bus-zero-relative ECAM base from each inclusive bus
range. It validates the root checksum, bounded unique table pointers,
MCFG checksum, revision, reserved fields, length, at most 64 allocation
records, 1 MiB alignment, checked physical arithmetic and both
segment/bus and physical overlap. Inaccessible entries are incomplete
evidence rather than an absent MCFG. If an otherwise valid MCFG is
available but another root entry is inaccessible, its known apertures
still exclude overlapping MMIO, but absence of overlap is unknown.

The cached gpuinfo output reports table state, number of allocations,
firmware RAM overlap for known below-4GiB apertures, segment-zero bus
coverage, BAR-base-page and full EA-candidate overlap counts, without
raw addresses. The actual boot and runtime MMIO lease gates reject
an overlap anywhere within a proposed resource extent, even outside
the mapped page. Disposable paging/SMP probe images alone contain a
separate synthetic ECAM exclusion to verify actual no-PTE/no-lease
behavior; it is not shown as discovered firmware and no physical byte
is accessed. The normal image contains no synthetic exclusion.

MCFG reserves configuration space, not endpoint BARs; a listed bus,
a non-overlapping range or a non-RAM aperture do not establish host
bridge translation, `_CRS` apertures, exclusive BAR ownership, DMA
isolation or permission to access hardware. No ECAM mapping or
configuration access is added. No AML or nonzero-segment enumeration.

Local verification (2026-12-30, base `5f7fc531`): host ASan/UBSan
MCFG and IOMMU parser tests passed; the ordinary ISO and FAT32 built.
Six protected GPU text/foreign/graphics cases, both QEMU firmware
snapshots, both PCI bridge cases, two paging boots and two SMP boots
passed (14 guest/snapshot cases, 1/4 vCPU where applicable). The
paging/SMP runners require the full-extent conflict-denied markers;
the fixture cannot grant a mapping. The physical GPU acceptance
remains pending; revalidate after integrating later main changes.

Integrated validation on 30 December 2026: merged the Intel and AMD
requester changes and current main c35bd602; host ASan/UBSan and all
14 guest/snapshot cases passed. After integrating the architecture
profiles (main 0794ca30, #609), both normal and probe images were
reconfigured with KOS_ARCH=i386 and check-arch verified ELF32 Intel
80386 kernel and user executable. Kernel binaries were byte-identical
to the preceding run (normal SHA-256 63bfe6cd..., probes ec16a515...).
The FAT32 image was regenerated; all 14 cases were repeated and passed:
six protected GPU cases, two ACPI firmware snapshots, two PCI bridge
fixtures, and paging/SMP at one and four vCPUs. The AMD fixture checks
the actual virtual VGA requester; the ECAM probe asserts the real
boot/runtime exclusion gates. No native physical MMIO or DMA is enabled.

### Cross-function BAR conflict evidence (#300)

The existing segment-zero PCI boot scan now records a bounded table of
up to 128 stable conventional type-0 endpoint snapshots (including
network and audio peers). Capture reads aligned configuration DWORDs
and rejects changed identity, command, header or BARs. It never writes
all-ones sizing probes or device registers. Other header types are
counted, not treated as endpoint BARs; failed or truncated capture and
malformed EA are reported as incomplete. Fixed EA declarations are
accepted as *evidence* only, with their range arithmetic checked again.

For each display function, the cached protected gpuinfo diagnostic
counts peer functions, memory BAR pairs, same-base-page candidates,
EA extent hits, and pairs with unknown extent. A hit includes either
observed base lying in the other's declared EA span. A 64-bit BAR
continuation is never a separate address. Decode-disabled assigned
BARs are included as potential resource conflicts, not active decode.
No raw addresses are exported. There is deliberately no "exclusive"
or "clear" result: ordinary BARs lack sizes, ROM/bridge/VF resources
and host bridge translation are not established by this snapshot.
This is negative/diagnostic evidence only, not a trusted platform
allocator and not a new MMIO or DMA authorization path.

Local verification (2026-12-30, base `fa02b075`): host ASan/UBSan
passed the type-0 stable capture, different-function base page and EA
overlap, unknown-size, duplicate/truncation and overflow cases. Normal
ISO/FAT32 built; six protected GPU text/foreign/graphics cases and
both PCI bridge fixture cases passed at 1 and 4 vCPU (8/8). The
protected reports asserted the presence of the bounded conflict
diagnostic and continued to deny native authority. This is virtual
evidence only; no physical BAR extent or translation has been certified.

Revalidation (2026-12-30, merged base `a8b7889e`, after #612):
host ASan/UBSan, ISO/FAT32 and ELF32 architecture check passed.
Protected GPU text/foreign/graphics (6/6), PCI bridge fixtures (2/2)
and CPUload regression matrix (9/9, including 16 workers at four vCPU)
all passed under QEMU TCG. The native authority boundary remains
unchanged; no physical resource acceptance is claimed.

### Bounded ACPI definition-block capture for the root resource provider (#300)

The boot-only ACPI reader now separately inventories the FADT and its DSDT
and SSDTs in root-table order, using the [ACPI 6.6 system description
tables](https://uefi.org/specs/ACPI/6.6/05_ACPI_Software_Programming_Model.html)
(section 5.2, FADT/definition blocks). It validates the complete RSDT/XSDT,
unique root pointers, table-header extents and nonoverlap including
unrelated headers; unreadable entries make the chain incomplete. It
requires one checksum-valid FADT, selects nonzero X_DSDT over DSDT when
present, and never falls back to the legacy address after an inaccessible
extended pointer. A DSDT cannot be a root entry or overlap the root or
any other table. Only FADT, DSDT and SSDT bodies are copied/validated by
this decoder; no FACS, GAS/register, or AML reference is followed.

The DSDT and SSDT envelopes are checksum checked with the existing
firmware-only Reader, at most 64 KiB per table, 16 definition blocks and
128 KiB total. The private kernel snapshot contains byte offsets and
lengths, DSDT first then SSDTs in firmware root order, not retained table
pointers. Its complete flag, usable length and count are cleared on
every incomplete/invalid capture; no partial definition set is offered.
The boot log and protected gpuinfo expose aggregate lengths/counts and
state only, not locations, table bytes or privileged access. A missing
handoff, inaccessible root, oversized table, or incomplete chain is
diagnostic, not permission to guess resources. AML is never interpreted
or executed; _CRS/_SEG/_BBN provenance, an actual namespace/resource
provider and independent aperture/exclusivity authority remain pending.
No ECAM, native MMIO, bus mastering or DMA is enabled.

Host ASan/UBSan tests cover both legacy and extended FADT pointers,
root ordering, snapshots reset on failure, checksums, malformed lengths,
inaccessible/above-4-GiB pointers, aliasing, duplicate FADT, and count/byte
caps. Both real isolated QEMU q35 BIOS snapshots passed using the same
decoder: Intel DSDT 8269 bytes, AMD DSDT 8286 bytes, no SSDTs advertised
in either fixture; DMAR/IVRS requester evidence preserved. These are
virtual firmware envelopes, not live KOs AML interpretation. Local base
9f6a561e (30 December 2026).

The i386 ISO/FAT32 build and check-arch verified ELF32 Intel 80386.
All six protected GPU regressions (text, foreign denial and graphics
at one and four vCPUs), including boot and protected gpuinfo definition
diagnostics, and both QEMU ACPI snapshot fixtures passed: 8/8 scenarios.
No native physical capability is activated by these tests.

### Static AML root evidence profile (#300)

The host-only decoder consumes the complete private ACPI definition snapshot
and recognizes a deliberately narrow literal subset of [AML grammar](https://uefi.org/specs/ACPI/6.5/20_AML_Specification.html):
absolute Scope(\\_SB_), direct Device declarations, and static Name objects
for _HID (PNP0A03/PNP0A08), explicit _SEG, _BBN and literal _CRS Buffer.
Package lengths, every definition envelope, namespace names, integer bounds
and exact buffer lengths are checked. The existing resource-template decoder
validates the resulting _CRS. The entire DSDT and SSDT set must fit this
profile; a single unknown term, alias, method, operation region, unresolved
reference, malformed object, duplicate declaration, overlapping segment bus
range or overlapping CPU aperture invalidates the usable result. No byte
signature scanning, zero-fill, inferred defaults, AML execution or partial
candidate list. Up to eight root declarations. This deliberately does not
handle general firmware namespaces (including QEMU's normal AML); unsupported
is a valid fail-closed result. No runtime driver integration, trusted resource
authority, MMIO or DMA is added.

Local verification (31 December 2026, base #644 f81322bf): host
ASan/UBSan positive literal declarations and translation, duplicate/bus/CPU
conflict rejection, unsupported names/methods/regions, truncated snapshots,
10,000 malformed AML inputs and the existing ACPI/MCFG/DMAR/IVRS tests
passed. Freestanding header syntax passed for i386 and x86_64. Both isolated
QEMU firmware captures (Intel and AMD) preserved their existing diagnostics
and rejected the unsupported namespace with zero roots. No new runtime or
physical validation is claimed.

Revalidation after integrating main 11b02878 (#644 and x64 SMP #643):
ASan/UBSan, both QEMU firmware captures and freestanding m32/m64 syntax
passed again. The new decoder remains host-only.

### Boot-only PCI root resource cross-check (#300)

The literal namespace profile is now inspected once during the ACPI boot
capture into caller-owned bounded storage, not a large kernel stack object.
Any failure clears every root record. The protected gpuinfo snapshot reports
only root state/count and per-display summary counts. A candidate entire EA
extent is cross-checked against the explicit segment-zero bus-zero root,
positive-decoding bridge path (including subordinate bus range and overlapping
active downstream windows for a root-bus endpoint), translated CPU extent,
MCFG/ECAM and firmware RAM exclusions, and bounded BAR conflict evidence,
including same-function BARs. Unknown, contradictory, malformed or unsupported
evidence cannot be counted as consistent. Missing root declarations are
reported as root-unknown; unknown extents remain unknown rather than being
replaced by one BAR page. No physical addresses or AML bytes are exported.
Even consistent evidence is not authority: the reserved framebuffer, ROM,
VF, host assignments and actual exclusivity still require independent proof.
The cross-check returns diagnostic counts only; no mapping, DMA, new privilege
or changes to the existing lease gate. General AML and nonzero-segment/root
enumeration remain unsupported.

Local verification (31 December 2026, #646 head 084543d3): ASan/UBSan,
freestanding header syntax -m32/-m64, positive synthetic translated range,
bridge/ECAM/RAM/peer/extent negative cases, existing firmware parsers and
10,000 malformed AML inputs passed. Normal ISO/FAT32 i386 and check-arch
ELF32 passed; two QEMU firmware captures Intel/AMD and all six protected
GPU regressions (text, foreign denial and graphics at 1/4 vCPU) passed.
The Ring3 diagnostics assert zero consistent BARs and report root-unknown
when normal QEMU firmware has no supported static root profile. No physical
resource acceptance is claimed.

### Requester-specific DMA reservation evidence (#301)

The read-only firmware model now builds a private, bounded union of the
applicable Intel RMRR and AMD IVMD ranges for an unambiguous segment-zero
PCI requester. It reuses the fully validated DMAR/IVRS scope/route parser,
records the exact selected remapping unit as an offset into the checked
snapshot (not an MMIO pointer), and normalizes page-aligned inclusive
ranges, merging adjacent and overlapping records without wrap. At most
64 disjoint ranges; any unresolved, malformed, unsupported, ambiguous,
unassigned or overflowing declaration clears the result. AMD outgoing and
incoming aliases are reported as shared, not isolated; unimplemented DMAR
records do not yield a complete exclusion list. All applicable IVMD memory
flags are treated conservatively as exclusions, not permission to map.

The preparatory contract checks the entire physical and bus spans separately
against that union, including the 64-bit endpoint and width limits; unknown
or overlapping evidence is distinct from no declared overlap. This is not a
verified domain, ACS/peer isolation proof, rights evaluation, IOMMU mapping,
Pin/Map adapter, DMA or bus mastering permission. In particular, a zero-range
result is not permission. Boot PCI inventory caches the state and counts
only for protected gpuinfo; no unit offset, addresses, DMA or MMIO exposed.

Local validation (31 December 2026, main 663fe092): host ASan/UBSan,
exact unit selection, merged/adjacent ranges and page edges, 64-range cap,
physical and bus overlap, incomplete/shared/unsupported denial, 1,000
normalized-union cases against an independent bitmap, existing firmware and
DMA contracts, and m32/m64 freestanding header syntax passed. The real
isolated QEMU Intel DMAR included an IOAPIC scope with bus 255, so the
requester reservation profile correctly refused incomplete evidence with
zero usable records. AMD VGA selected the declared unit and no IVMD ranges;
that remains declaration evidence only. Both QEMU captures, i386 ISO/FAT32
and ELF32 check, and six protected GPU text/foreign/graphics regressions at
1/4 vCPU passed (8/8 scenarios). Physical validation remains pending.

Revalidation after integrating #647 (main ac7d8a48): host ASan/UBSan, both
freestanding header architectures, i386 ISO/FAT32 and ELF32 check, both
firmware snapshots and all six protected GPU regressions passed again
(8/8 QEMU). Both PCI root and DMA reservation diagnostics were asserted.

### Boot-owned resource exclusions in PCI cross-check (#300)

An independent, read-only predicate reuses the bounded, copied `BootInfo`
from PMM. It checks the entire translated host-physical BAR and all pages
it touches against original typed boot records (low memory, loader
information, kernel, modules, framebuffer, ACPI reclaimable/NVS and bad
memory). Raw records preserve overlaps that normalization can otherwise
hide. Generic firmware Reserved ranges are not treated as either proof
of ownership or permission; usable RAM and ECAM remain separate checks.
The framebuffer extent uses checked 64-bit pitch, height and pixel
geometry and must match its boot reservation and the active boot
renderer when available. Duplicate Multiboot2 framebuffer tags, missing
or partial boot information, inconsistent geometry, dropped ranges,
unmatched modules and kept EFI boot services cannot yield a clear
result. An absent framebuffer declaration is unknown, not proof of
absence. Boot-owned overlap and unknown evidence deny consistency; both
are counted in the cached protected gpuinfo report. No address or boot
record is exported to Ring 3, no change to lease gates or MMIO/DMA
permission, and no new hardware access.

Local validation (1 January 2027, main 8553a1fb): boot information and
native IOMMU/root host suites with ASan/UBSan, protected-range and
framebuffer page edges, translated host span, malformed/duplicate and
incomplete evidence, above-4-GiB and overflow cases passed. Existing 400
random boot maps and firmware parser tests also passed. Freestanding
m32/m64 headers, ISO/FAT32 i386, ELF32 check, both Intel/AMD firmware
snapshots and six protected GPU text/foreign/graphics regressions at
1/4 vCPU passed (8/8 QEMU). The QEMU static AML profile remains
unsupported with zero consistent BARs; the additional diagnostic is
asserted without treating that as physical acceptance.


### IOMMU ACPI root-directory consistency (#301)

DMAR/IVRS capture first validates the bounded RSDT/XSDT directory and
declared extents of every child table, including unrelated headers.
Reject child/root overlap, child/child overlap, invalid lengths or duplicate
target tables before copying any remapping body. A missing child header
or target body leaves incomplete evidence; a changed target signature,
length or checksum is invalid. Both saved snapshot lengths are cleared
on any invalid or incomplete result, even if an earlier target was copied.
Unrelated table payloads are not read and no pointer inside a remapping
table is followed. This is boot-time firmware consistency, not a proof of
physical isolation or authorization to access the remapping registers.

### Conventional PCI peer topology evidence (#301)

Use only the already captured, bounded segment-zero type-0 endpoint and
positive-decode bridge tables. For a display function, cross-check its
stable inventory identity (including command flags), then classify all
other observed functions into mutually exclusive same-slot, same-bus,
common-bridge or other-path counts. A shared-path count identifies an
observed peer relationship, not an IOMMU group; shared-master is the count
of those peers whose boot snapshot reports the bus-master command bit
already set. No command bit is changed. Missing or unstable identities,
duplicate BDFs, unsupported headers, overflowing/truncated inventories,
contradictory bridge/endpoint records or unresolved routes clear the
entire result. Other-path and zero observed peers never establish
isolation. Root-bus relationships, ARI, SR-IOV, root complex routing and
PCIe extended ACS controls remain unverified.

Protected gpuinfo caches and reports aggregate counts only, explicitly
labelled ACS unverified and not isolation authority. No peer identities,
addresses, ECAM reads, config writes, IOMMU domain programming or native
DMA are added; the existing DMA/MMIO gate is unchanged.

Host coverage: sibling functions, same bus, nested/sibling bridge routes,
separate root paths, boot bus-master flags, exact target identity,
unknown, duplicate, inconsistent and out-of-range records, max-capacity
and overflow denial. The actual QEMU secondary VGA plus a PCI test
device on the same downstream bus exercises the positive shared-peer
path without assigning either device to a user process.


Local validation (1 January 2027, main 053d0bf4): host PCI bridge/peer and
IOMMU firmware suites with ASan/UBSan, freestanding m32/m64 header syntax,
normal i386 ISO/FAT32 and ELF32 check passed. The two secondary-bus QEMU
fixtures passed at 1/4 vCPU with an actual peer on the VGA's downstream
bus, and all six protected GPU text/foreign/graphics regressions and two
Intel/AMD firmware captures passed (10/10 QEMU scenarios). No physical
ACS, isolation domain, PCI ownership or DMA acceptance is claimed.


### PCI Enhanced Allocation capture stability (#300)

The conventional EA reader cross-checks its type-0 identity, command flags,
subsystem, BAR encodings and ROM against the previously captured endpoint.
It caches only DWORDs consumed in the bounded capability walk and compares
the relevant fields in a second read, including absent and empty lists.
Unstable identity, BARs, capability pointers/headers, EA entry fields or
extents clear all evidence as malformed. Unrelated volatile PCI status and
non-EA capability payload are not compared. No extended config access or
configuration writes are introduced. This is boot-time consistency evidence,
not an atomic capture, hotplug lifetime, resource authority or DMA permission.

### Conventional PCI expansion ROM evidence (#300)

The existing bounded type-0 snapshots also record the programmed expansion
ROM bus base and enable bit from aligned config offset 0x30, with repeated
read consistency checks. All-ones, reserved bits and enable without a base
yield unknown; zero means no programmed base observed, not proof of ROM
absence. A nonzero base is unresolved even when the ROM enable bit is clear.
The existing own/peer BAR cross-check counts a ROM base on the same page
or inside a declared target BAR as conflicting evidence and denies a
consistent result for any unresolved ROM claim. It never assumes a size
or treats a disabled decoder as available allocation space.

Only aggregate assigned, enabled, unresolved and BAR-hit counts appear in
protected gpuinfo. No ROM size probe, ROM enable, ROM content mapping,
configuration write, new Ring 3 authority, MMIO/DMA permission, VF or
type-1 ROM claim is added. A clear type-0 snapshot remains diagnostic only.


Local validation (1 January 2027, main b0fb6341): PCI, bridge, IOMMU/root
and synthetic TU116 host suites passed with ASan/UBSan, including the
ROM-enable bit, malformed/unstable registers, same page and declared-span
hits, exact boundary, unknown extent and root-check denial. Both m32/m64
freestanding headers, normal i386 ISO/FAT32 and ELF32 check passed. The
QEMU secondary VGA plus PCI test-device fixture passed with 1 and 4 vCPU;
the observed default firmware snapshot included an assigned, disabled ROM
and correctly retained an unresolved claim. All six protected GPU
regressions and both Intel/AMD firmware captures passed (10/10 QEMU).
No physical ROM resource or native device acceptance is claimed.

### Conventional shared-path requester unit comparison (#301)

At boot, compare the selected validated DMAR/IVRS unit of a display
function with that of type-0 peers in its slot, bus or common downstream
bridge, using the existing reservation evidence (private snapshot offsets,
never register addresses). The diagnostic counts same/different declared
units, alias-affected peers and unknown peers. An alias-affected peer may
have an incoming alias; this does not assert an alias with the GPU.
Incomplete topology, unavailable or ambiguous declarations, aliases on the
target, and more than 16 shared-path peers prevent a complete comparison.
The cap rejects the entire comparison rather than sampling. A successful
comparison is only firmware evidence: neither same nor different units
prove PCIe ACS, effective requester routing, a DMA isolation group or
authorization to pin, map, submit or enable bus mastering. No additional PCI
configuration access or physical DMA is performed.

### AMD IVRS alias cohort cross-check (#301)

Each incoming alias declaration is checked in both directions against the
same validated segment-zero IVRS snapshot. For a direct shared requester
we re-resolve every source ID (including every ID in an alias range);
its source must have a unique direct alias declaration to the destination
in the same IVHD unit. A source that is itself a destination, an
unassigned destination, conflicting or cross-unit routing, or ambiguous
source matching refuses the evidence. Querying the source also checks its
destination's complete cohort. A maximum of 16 source IDs bounds the
additional lookups; larger cohorts are incomplete, never sampled.
This checks declarations only, not whether the source functions exist in
the PCI inventory. The existing aliases-in count remains a count of
declarations, not IDs.
Even a consistent cohort is shared, not isolated: reservation evidence
does not authorize DMA for it. No hardware configuration, native DMA,
or proof of ACS/physical requester routing is added.


### DMA bus-span exclusivity on admission (#301)

The preparatory broker compares successful mappings within the same owner
lifetime and domain incarnation using the whole rounded IOVA spans.
An overlap or a malformed successful mapping beside older mappings makes
the entire owner's translation suspect: no new handle, queue permit or
synchronization may use those leases. Individual release cannot remove or
scrub them until the adapter has positively retired the whole owner
domain. Each original mapping must still prove removal/invalidation before
unpinning; a failed retirement or removal retains the charge. Adjacent
ranges and numeric IOVA reuse by genuinely isolated owners remain valid.
This defense does not establish physical RAM exclusivity or validate real
IOMMU page tables; those remain adapter obligations. Host simulator only,
with no native DMA or bus mastering enabled.


### Native DMA backing RAM exclusivity (#301)

IOVA isolation does not establish physical RAM exclusivity. Before any
mapping or disposal, the host broker checks a successful pin's token
and whole rounded physical range against every outstanding pin, including
all other owners, incarnations and quarantined leases. Adjacent ranges
and reuse after proven removal and scrub are allowed; duplicate live tokens,
overlapping ranges, missing tokens or ambiguous physical descriptors with
other live pins are not. A contract violation latches global quarantine
before any new mapping, invalidates queue permits across owners and refuses
further admission. Even successful domain retirement cannot prove how
to scrub or unpin ambiguous physical ownership. Retain every backing lease
and charge; the manager can request retirement of all domains, but this
adapter has no recovery/reconciliation contract, so the broker never
reopens. This intentionally fails closed in the host simulator. It cannot
undo a bad adapter's prior zeroing, does not verify ownership against RAM
outside the broker, and adds no real allocator, hardware DMA, IOMMU
programming or new user authority.


### Full endpoint identity consistency (#300)

The display and peer type-0 snapshots retain the complete PCI class tuple
(base class, subclass, interface and revision). The display capture now
rechecks identity, subsystem, command, header type and every BAR encoding
in bounded conventional configuration reads. Unrelated volatile PCI status
is ignored, but an inaccessible command/header read cannot pass a masked
comparison. An unstable ROM remains diagnostic unknown. The EA reader and
resource-conflict and shared-path peer diagnostics cross-check the full
identity rather than treating a matching vendor/device and BDF as sufficient.
Mismatch yields malformed/incomplete evidence, not resource consistency.
No extra configuration writes, extended access, new authority, hardware
DMA or hotplug guarantees are introduced.


### Bind bridge inventory to the classified PCI function (#300)

A non-type-0 function is now classified by a repeated conventional ID and
header byte read. Each observed BDF enters exactly one classification path
at boot: a captured type-0 endpoint, or a non-type-0 header. The latter
can produce one positive-decode type-1 bridge only if its independently
rechecked vendor/device, BDF and full header byte agree. Unsupported
headers, changing identities or truncated inventories mark bridge and
endpoint evidence incomplete; matching independent counts is not proof
of correspondence. No type-specific registers are read for unsupported
headers; no configuration writes, new resource authority, active
remapping, native DMA or hotplug guarantees are introduced.


### IOMMU ACPI directory sampled stability (#301)

The full RSDT/XSDT header must match the initial short read. After
validating the directory and capturing targets, re-read each child
header and compare signature, length, revision and checksum byte, then
re-read the root and compare its complete header, checksum and ordered
child addresses. The second sample rejects even a reordered directory
with a correct checksum and changes to unrelated header evidence.
A target body must also agree with its saved relevant header fields.
Unavailable final reads are incomplete; mismatches are invalid. Both
snapshot lengths are cleared and no absence or target evidence is
accepted. Child payloads other than DMAR/IVRS are never read; neither
DMAR/IVRS body is reread. This is bounded sampled consistency rather than
atomicity, body immutability or physical DMA isolation authorization.


### ACPI MCFG directory consistency (#300)

The MCFG discovery path checks the root header against its full read and
validates each accessible sibling's declared physical extent against the
root, other extents and every representable sibling header before reading
the MCFG payload. Duplicate targets or overlapping declarations are
invalid. A second observation of accessible child signatures, lengths,
revision/checksum fields and the entire ordered root directory rejects
observed changes (including a checksum-preserving pointer reorder).
Inaccessible entries remain incomplete, including on the second pass;
neither invalid nor incomplete evidence can establish bus coverage or
absence of overlap. Already decoded, checksum-validated ECAM apertures
remain conservative conflict exclusions if a later check fails, never
positive resource authority. No unrelated table payload or ECAM byte
is read; this bounded boot sample does not establish an atomic snapshot,
hotplug safety or native MMIO/DMA permission.
