# Physical AMD/NVIDIA validation matrix (#312)

Tracking: #299; prerequisite #311. **No native AMD or NVIDIA model has
passed physical 3D validation.** The current native renderer is CPU with
the firmware framebuffer. This is the initial evidence ledger and
acceptance protocol, not a compatibility list or an authorization to
boot, enable DMA, install firmware or operate a physical device.

## Model and platform matrix (28 December 2026)

| Candidate | Physical inventory | Native KOs boot / resource authority | Firmware / device work | Native 3D, timing and recovery | Status |
| --- | --- | --- | --- | --- | --- |
| NVIDIA GeForce GTX 1660 Ti (TU116), PCI 10de:2182, subsystem 103c:8556, PCI rev A1 | Present on the Windows desktop; VBIOS 90.16.20.40.d8 recorded in the earlier study, Windows allocations below 4 GiB | Not run; BAR indices, trusted extents, silicon revision, IOMMU and native boot mode unverified | Reference GSP-RM 570.144 catalog only; not selected, installed, authenticated or started; no real channel or fence | Not run; no physical frames, timing, memory, or loss evidence | Inventory only; blocked, see #300/#301/#307–#310 |
| AMD Radeon | No physical Radeon identified on the available machine; ASIC/PCI tuple/revision/firmware unknown | Not run; candidate and bench not selected | No firmware chosen; no native work | Not run | Blocked by #303–#306 |
| Other AMD/NVIDIA models, other revisions, x86-64/ARM | Outside verified scope | Not run | Not run | Not run | Unsupported/unverified |

A Windows PCI observation is not a KOs resource authority or silicon
read. The i386 native stack currently uses non-PAE physical addressing.
UEFI, x86-64 and ARM are separate architecture milestones. Do not copy
an i386 result into a different architecture, firmware or board revision.
The NVIDIA desktop has only one reported display adapter; an independent
recovery path and approved disposable bench have not been established.

Model-specific prerequisites:
[common PCI and DMA contracts](gpu_native.md),
[AMD selection](gpu-amd-selection.md),
[TU116 identification](gpu-nvidia-tu116.md),
[GSP reference catalog](gpu-nvidia-gsp.md),
[channel simulation](gpu-nvidia-channel.md) and
[scene capture comparison](gpu-nvidia-scene.md).
The physical row can progress independently per manufacturer.

## Evidence already available (not native physical acceptance)

| Scope | Evidence and result | What it cannot prove |
| --- | --- | --- |
| #300–#302 common contracts | Host tests for PCI/BAR plan, DMA lease/isolation rules, bounded queue/fences and quarantine; actual boot/runtime supervisor PTE leases and TLB acknowledgments in QEMU; opt-in desktop simulated queue fixture exercising actual Ring 3 input and window lifetime | Independent physical extent authority, real IOMMU isolation, hardware quiescence |
| #307–#310 NVIDIA preparation | Synthetic exact-board and silicon decoder, 11 firmware preflight tests, 3 channel simulation cases, 15 CPU scene/comparator cases; #581 merged (commit d1b43f6, [CI run 52381926370](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52381926370), 45 checks successful, three skipped, NET 59/59) | Native register read, firmware signature or startup, native copy/clear or shaders, physical image |
| QEMU TCG without 3D (1/4 vCPU) | Six Ring 3 binary scenarios covering text, foreign-image denial and graphics; no 3D device, resource baseline restored | Physical KOs boot or accelerated PCI device |
| #311 diagnostics ([PR #582](https://github.com/JavierRodriguez78/KOs-System/pull/582)) | Local build: 367/367 host renderer tests; eight QEMU scenarios including display-only at 1 vCPU and VirGL at 4 vCPU; 6/6 again against main after #581; #582 merged (commit 8187bce2, [CI run 52388996596](https://github.com/JavierRodriguez78/KOs-System/actions/runs/52388996596), 45 checks successful, three skipped, NET 59/59) | Native AMD/NVIDIA integration; label VirGL is not proof of physical acceleration |
| Virtual host acceleration | The existing [virtual inference validation](gpu_validation.md) identifies WSL D3D12 versus llvmpipe; one late inference in the long run is explicitly retained | Native 3D driver, native timing or native memory |

For #311's local VirGL test the host reported LLVMPIPE (LLVM 20.1.2,
256 bits), not GPU execution; virtual resource counts returned from
(1 context, 2 resources, 244 KiB) during use to (0, 0, 0) after closure.
Do not infer physical performance from these numbers. VirGL on a
hardware-backed host, PCI passthrough, and bare-metal KOs are distinct
test modes; record each separately.

## Per-board evidence record

Before running any physical work, record an immutable run identifier,
date, exact KOs commit and SHA-256 of ISO/seed/test binaries, CPU and
architecture, firmware boot mode and firmware framebuffer, PCI vendor,
device, subsystem, PCI and separately verified silicon revisions, BAR
extent/addressability status (no raw addresses in public reports),
driver and shader toolchain versions, licensed firmware manifest with
hashes and signature-validation result, and the bench/recovery checklist.
Keep any private machine inventory and logs private; no serial numbers,
UUIDs, credentials or physical addresses in the published matrix.

For every phase record PASS, FAIL, BLOCKED or NOT RUN, exact test
configuration and raw evidence location. Unknown information stays
unknown; a successful lower phase does not imply later phases passed.
Never overwrite a failed trial with a retry. Record both.

| Gate | Required evidence before the next phase |
| --- | --- |
| Boot and safe baseline | Explicit approval; independently recoverable machine; disposable image/data disk; independent diagnostic console; cold boot and reboot logs; CPU/VBE or firmware framebuffer usable. No change to production disks/BIOS/firmware. Stop if boot/recovery is not verified. |
| PCI/resources/MMIO (#300, #303/#307) | Exact model and revision; trusted exclusive resource extents and no aliases; safe, bounded read-only mapping; evidence of unchanged console and release. No destructive BAR probing. |
| Isolation and queues (#301/#302) | Verified requester isolation, bounded allocations, typed operations and fences, owner denial, quarantine and positive quiescence proof. Absence of isolation is a blocker, not a fallback to unrestricted DMA. |
| Signed native startup (#304/#308) | Exact approved firmware/license/toolchain provenance, authenticated complete boot chain, bounded liveness, independent recovery. No signature bypass or persistent firmware changes. |
| Native transfer (#305/#309) | Completed real device operation, coherent exact readback, untouched guards, fence and owner lifetime, bounded time and verified teardown. |
| Native scene (#306/#310) | Fixed triangle, depth/textured scene, alternate angle and recreated context; native submission/completion provenance and independent CPU-oracle comparison at fixed thresholds. No stale or CPU-rendered candidate. |
| Integration (#311) | Ready backend in existing Ring 3 demos; software forced stays CPU, mandatory hardware refuses unavailable/lost device, auto safe fallback; ownership and resource cleanup preserved. |
| Performance and failure (#312) | Comparable CPU/native observations per boot; missing/incompatible firmware refusal; validated bounded recovery on device loss; no production-disk modifications or unproven freeing of quarantined buffers. |

Only after prerequisites, separate authorization and the recovery gate
are satisfied can a native test be executed. Missing/incompatible
firmware should be tested using a refused/absent artifact on a disposable
test configuration, never by modifying a signed blob, flashing firmware
or disabling authentication. Inject device loss in a verified reversible
test backend first; the physical recovery case remains blocked until
safe recovery and quiescence can be demonstrated. Do not unplug the
active display or interrupt DMA to simulate a failure.

## Comparable rendering measurements

Pre-register the workload, repetition count, valid/invalid-run criteria
and budgets before any measurement. On the same approved physical
machine and exact image, run matching 320x240 textured cube workloads
and the fixed offscreen scene, with unchanged scene, CPU count,
resolution, timing source and power settings. Alternate ordering
CPU–native then native–CPU across cold boot and reboot; at least three
complete trials for each mode and boot condition. No concurrent
benchmark workload. Abort on unsafe behavior or missing provenance.

The existing protected cube can collect one aggregate per trial on the
authorized disposable disk, for example (use distinct output filenames
and record the mode and actual reported backend):

```text
cube3d 320 240 --software --bench 20 --log cpu-run-01.txt
cube3d 320 240 --hardware --bench 20 --log native-run-01.txt
```

Run from a writable directory on the disposable KOs disk; these filenames
are examples, not assumed to be installed. The current program excludes
two seconds of warm-up and records completed frames, elapsed time,
mean frame/render/present microseconds and device loss, not per-frame
percentiles or native fence latency. Forced hardware on an unvalidated
native build must fail; never use the resulting CPU or VirGL timing as
a native measurement. The current protected `--copy` option is not a
native copy benchmark: it falls back to CPU in auto and fails in forced
hardware mode. Report copy cost only with a future verified native
readback/copy measurement (same scene and presentation route, bytes and
elapsed time recorded), never infer it by subtracting unrelated runs.

For a real native backend capture timestamps for enqueue, positive fence
completion, coherent readback and presentation, counts of successful
frames/draws and bytes, and per-sample timing on the same clock. Record
p50/p95 and maximum for frame and fence latency from the raw samples;
if only aggregate data exists, label it as mean and leave percentiles
unavailable. Capture baseline, peak, after close and after recovery:
contexts, resource bytes, pinned RAM, VRAM and quarantined bytes,
with counters' provenance. Compare matched trials, including failed
or timed-out frames; do not claim speedup absent comparable evidence.
Preserve CPU-rendered reference frames and separately captured native
frames; use the [fixed comparator](gpu-nvidia-scene.md) and bind the
candidate to native fences and readback. A pixel match is not proof of
GPU provenance.

## Reproduce the current nonphysical checks

On a Linux/WSL development host with the project's usual dependencies:

```sh
cmake -S . -B /tmp/kos-gpu-matrix
KOS_QEMU_ACCEL=tcg cmake --build /tmp/kos-gpu-matrix --target ring3-gpu-bin-test -j8
cmake --build /tmp/kos-gpu-matrix --target gfx3d_tests -j8
```

These use disposable QEMU images and host simulators; do not use the
installed operating system's disks. The documented native_scene_reference
and native_scene_compare tools compare CPU/reference artifacts only.
No physical driver is installed or activated by these checks.

## Publication rule

A board/revision may be listed as native-supported in the README only
after all applicable physical gates pass with reproducible, reviewed
evidence for the exact mode and architecture. Until then keep the
model row BLOCKED/NOT RUN and #312 open. Do not mark the #299 epic
complete on the strength of the virtual, simulated or host results.
