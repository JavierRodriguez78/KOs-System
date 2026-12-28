# NVIDIA GTX 1660 Ti TU116 identification (#307)

Status: preparatory, physical acceptance blocked. Related: #54, #299,
#300 and #301. The existing firmware framebuffer and CPU renderer remain
the only native display path. No new runtime device, syscall, MMIO access,
bus mastering, firmware loading, display change or GPU work is enabled.

## Candidate and evidence

The available Windows desktop is an i7-9700F with no integrated GPU and
one GTX 1660 Ti (PCI 10de:2182, subsystem 103c:8556, PCI revision A1).
The Windows memory allocations observed in #300 were below 4 GiB; they
are not evidence of KOs' BAR extents or of silicon revision. The board
is a candidate, not an accelerated device. No native boot or physical
GPU register read has taken place.

Public references reviewed on 28 December 2026:

* [NVIDIA open-module README](https://github.com/NVIDIA/open-gpu-kernel-modules)
  lists device 2182 and limits its Linux build targets to x86_64/aarch64.
  Our i386 kernel cannot load those modules. GSP and user-space stack
  versions must correspond to the driver version.
* [NVIDIA register definitions](https://github.com/NVIDIA/open-gpu-kernel-modules/blob/main/src/common/inc/swref/published/nv_ref.h)
  describe the read-only PMC_BOOT_0 at BAR0 offset zero: revision fields
  in bits 7:0, implementation in 23:20, architecture in 28:24, and an
  extended architecture bit at 8 on newer devices.
* [Linux Nova GPU identifiers](https://github.com/torvalds/linux/blob/master/drivers/gpu/nova-core/gpu.rs)
  identifies TU116 as 0x168. [Mesa NVK](https://docs.mesa3d.org/drivers/nvk.html)
  supports the Turing family using the Linux kernel driver; this does not
  provide a native KOs driver.
* [NVIDIA Nouveau firmware extraction reference](https://github.com/NVIDIA/open-gpu-kernel-modules/blob/main/nouveau/extract-firmware-nouveau.py)
  records TU116-specific/shared bootloader relationships; the
  [upstream firmware repository](https://gitlab.com/kernel-firmware/linux-firmware)
  is the place to establish exact paths, versions and redistribution
  terms before selecting blobs. The reference does not authorize loading
  arbitrary binaries or bypassing signature checks.

## Offline plan and decode

The standalone kernel-internal header nvidia_tu116_probe.hpp checks the
exact observed board PCI identifiers (including subsystem and PCI revision)
and VGA display subclass/interface. It requires independently verified
recovery readiness, already-enabled PCI memory decoding and disabled bus
mastering; it does not change PCI configuration to meet these conditions.
BAR0 must be non-prefetchable memory with trusted extent. It uses #300's
checked plan for a four-byte register on exactly one supervisor-only,
read-only, uncached page; the plan is not a mapping or grant. Reject unknown
extents, invalid/unassigned/I/O/prefetchable BARs, addresses outside the
i386 physical limit and invalid window alignment.

The decoder accepts two stable, independently obtained 32-bit little-endian
samples of that one register only. Zero, all ones, changed samples, another
chip, and extended architecture encodings are rejected. It reports the
silicon major/minor fields separately from PCI revision. An A1 PCI revision
does not prove an A1 silicon revision. Tests use synthetic values only.
The current kernel has no production caller, mapping or read callback;
nothing in the boot path changes. A future adapter must bind the verified
extent to the current BDF, serialize access, prove exclusive mapping and
fault containment (including a possibly non-returning hardware read),
recheck live PCI state and revoke the mapping without changing scanout.
Neither the plan nor decoder provides that authority. No arbitrary
register access, raw values or physical address are exported to Ring 3.

## Recovery gate for a physical bench

1. Confirm a separate/recoverable bench and explicit authorization for
   native boot. Since the only available card drives the display, prove
   an independent diagnostic output (serial captured by another machine,
   or another verified display adapter) and a known-good recovery path.
   Confirm that the boot image, serial capture and disposable disk work
   before any native GPU probe. Do not edit the installed OS or firmware.
2. Keep the firmware framebuffer, capture baseline PCI/console evidence
   and verify all native resource extents and their ownership; a Windows
   BAR observation cannot substitute for the platform authority.
   If decoding is disabled or bus mastering is active, stop rather than
   modifying the live display device. No destructive BAR sizing.
3. Only after #300 provides a validated mapper and the independent bench
   and fault containment are confirmed, allow the bounded read-only
   identification path. Record PCI tuple, silicon ID/revision and
   diagnostics; unmap and confirm the same console output. Abort if any
   observation is uncertain. No GPU work, reset, clocks or DMA.
4. Return to the known-good boot; compare baseline and report results.
   If hardware is lost or the recovery path is unverified, leave #307
   blocked. No automatic activation, including after a successful read.

## Firmware feasibility and next milestone

GSP-RM is a candidate route on this Turing GPU, not a validated boot
route for KOs. Select one supported immutable upstream version only after
the exact physical chip and board revisions are known. Establish exact
signed firmware paths and hashes, the corresponding upstream driver/RPC
protocol and each blob's license/redistribution conditions; validate
memory address width, isolation, recovery, bounded boot timing and
independent diagnostic output before loading any firmware. Do not copy
Linux kernel modules or use proprietary user-space binaries as a KOs
driver. No blob has been downloaded or selected here, and the GSP
implementation (#308) remains blocked by native resource/identity and
firmware validation. See [the #308 offline GSP provenance preflight](gpu-nvidia-gsp.md)
for a pinned, non-executable reference catalog and the remaining gates.

The #307 acceptance criterion is a real native read with unchanged
console and no DMA/work. A synthetic decoder pass cannot satisfy it.

## Local evidence (28 December 2026)

On main a723eda, the isolated TU116 plan/decoder and existing native PCI
tests passed under ASan/UBSan, and the header compiled freestanding for
i386 (ELF32). The normal ISO and FAT32 seed built successfully. The
integrated ring3-gpu-bin-test target passed all six QEMU TCG scenarios
(text, foreign access denial and graphical CPU fallback at 1 and 4 vCPU),
GPU compute command tests and native PCI/DMA host tests. In both graphics
cases no native device appeared, and resource counts returned to baseline.
These are regression and synthetic contract checks, not physical identity
or firmware evidence.
