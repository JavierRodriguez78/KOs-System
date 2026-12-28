# Native AMD Radeon selection and prerequisites (#303)

Tracking: #299. Status: **blocked by unavailable Radeon test hardware**.
The common preparation in #300, #301 and #302 does not establish a
native PCI resource authority, IOMMU isolation or device recovery.

## Read-only inventory, 28 December 2026

Windows CIM and the present-only Display PnP inventory on the available
desktop agree: the only present display controller is NVIDIA GeForce
GTX 1660 Ti, PCI `10de:2182`, subsystem `103c:8556`, revision A1.
The processor is Intel Core i7-9700F. No AMD Radeon display controller
was observed. This is not an inventory of every other computer or
uninstalled card the maintainer may own. Windows reported
VirtualizationFirmwareEnabled and SecondLevelAddressTranslationExtensions
as false; those properties do not establish native VT-d/IOMMU support
or configuration. No firmware, BIOS setting, driver, MMIO, bus master,
boot configuration or disk was changed.

Consequently there is no verified AMD PCI identifier/revision, ASIC,
IP block set, compatible firmware set, or physical Radeon test bench.
Do **not** pick an AMD family or advertise support solely from a
commercial model name, a Linux compatibility table or a virtual GPU.
Keep #303 open until a specific card is accessible and its prerequisites
are documented; #304–#306 must not activate any native hardware before
this and the common safety barriers are satisfied. #307 is the separate
NVIDIA milestone and is likewise not satisfied by Windows inventory.

## Selection criteria for a card supplied by the maintainer

Prefer a supported discrete Radeon actually available on a separate
recoverable test host, preferably with another verified display path.
An established GCN or RDNA device may be worth investigating, but no
family is selected here. Compare the exact ASIC's support in
[Linux AMDGPU](https://docs.kernel.org/gpu/amdgpu/index.html)
and [Mesa RADV](https://docs.mesa3d.org/drivers/radv.html); the latter
is a userspace driver relying on an operating-system kernel driver.
Linux modules or Mesa Linux shared objects cannot simply be installed
in KOs. Public references do not guarantee that a given board is
supported on non-PAE i386.

| Evidence required before selection/activation | Current status |
|---|---|
| Physical board and test host, access/owner consent, PCI vendor/device, subsystems and revision | Radeon unavailable; no family selected |
| ASIC and exact per-product IP block versions, VRAM and firmware version | Unknown; derive after hardware identification |
| Verified PCI resource extents and addresses, no RAM/framebuffer aliases (#300) | Native resource authority and read-only MMIO evidence pending |
| Addressability on i386, BARs below 4 GiB or a separately validated wider platform | Unknown for Radeon; never truncate addresses |
| Requester isolation / IOMMU domain and revocation proof (#301) | Pending; simulated contract is not hardware evidence |
| Bounded native submission/fences, device-loss recovery (#302) | Pending physical adapter and bench |
| Firmware manifest: exact file names, immutable upstream revision, SHA-256, license and provenance | Cannot establish without ASIC/IP identification |
| Recovery console, alternate display, isolated boot media, disposable data disk | Bench not confirmed |
| Initial offscreen transfer, then textured/depth-tested 3D without altering scanout | Blocked until all prerequisites are satisfied |

## Hardware blocks and firmware research checklist

The [AMDGPU core documentation](https://docs.kernel.org/gpu/amdgpu/driver-core.html)
explains that different products combine separately versioned IP blocks.
For the chosen ASIC determine its memory translation/controller, interrupt
aggregation, firmware/security processor and transfer/graphics engines, and
which display/power-management components must remain untouched. Driver
requirements vary across GCN and RDNA. On platforms using the PSP,
firmware authentication is enforced. Never disable checks, patch signatures,
or infer that a Radeon avoids signed firmware.

After identification, cross-reference the exact hardware and driver
revision with the upstream [linux-firmware repository](https://gitlab.com/kernel-firmware/linux-firmware),
its WHENCE manifest and applicable per-file license. Record each approved
blob's path, SHA-256, upstream revision, purpose, required IP/board
revision, redistribution conditions and signature/validation path.
Review licenses of any source reused from AMDGPU and Mesa separately.
No firmware file has been selected, downloaded, copied, installed or
redistributed in this preparatory step. The exact manifest remains
unknown until a usable physical board is chosen.

## Recoverable validation sequence

1. Confirm a Radeon and separate or safely recoverable machine; capture
   read-only host inventory and exact identifiers. Verify alternate
   display/serial diagnostics and an independent route back to the
   known-good OS, before booting an explicitly approved disposable KOs
   image. Do not change the main PC's video, BIOS, Secure Boot or storage.
2. Confirm KOs PCI inventory with firmware framebuffer/CPU renderer
   still intact. Prove exclusive resource extents and addressability
   before mapping even a read-only aperture. Do not size live BARs by
   writing to them; no physical access without the resource authority.
3. Separately validate requester domain isolation, bounded allocations,
   queue cancellation and recovery. No bus mastering or GPU work until
   #300/#301 and the physical validation of the #302 contract permit it.
4. Only then authorize exact, licensed, verified firmware and an
   offscreen minimal transfer under the tested policy; retain firmware
   framebuffer for presentation. If hardware is lost, keep buffers
   quarantined until quiescence is proven; fall back to CPU. Do not
   change display mode, clock/voltage or persistent firmware.
5. The first 3D scene, physical performance/latency and driver selection
   are separate subsequent milestones. Stop on any unknown resource,
   isolation, firmware version or recovery ambiguity.

No hardware-specific firmware, ASIC choice or initialization code can
be validated on the available NVIDIA-only host. This document records
the decision gate, not Radeon compatibility.
