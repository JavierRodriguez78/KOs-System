# Native GPU: the target card and why 3D stays on the CPU (#54)

[virtio-gpu](virtio_gpu.md) draws 3D in QEMU through the host. Booted on a
real PC, KOs has no virtio-gpu, and [gfx3d](gfx3d.md#backends) draws on the
CPU. #54 asked which physical card a native driver should target, and how
it would start, reach memory and get commands. This page is that study.
Its conclusion: **the card is blocked for 3D, and KOs keeps the CPU
renderer when booted natively.** #55 (a first scene on the card) waits on
that.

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
- **An AMD card.** The register documentation and the open drivers
  (amdgpu, radeonsi) are public. It needs AMD's firmware too, but no
  signed-firmware handshake like NVIDIA's ACR.
- **This card through the GSP**, using NVIDIA's open modules as the
  reference for the RPC protocol, and Mesa for the shaders. This is a
  project of its own, with its own issues: first the card answering and
  its chip ID read through BAR0 (`PMC_BOOT_0`), then the GSP booted, then
  memory, a channel, and a clear.

Each would reopen #55 with a concrete card.
