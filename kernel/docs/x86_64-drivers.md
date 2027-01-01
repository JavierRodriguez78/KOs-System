# x86-64 base drivers and first desktop (#388)

Part of the x86-64 port (tracker #378). Once the processes of #385–#387
have run, the BSP starts the base drivers (`kernel/arch/x86_64/drivers64.cpp`)
and then shows a desktop on the firmware's framebuffer. Its idle loop
becomes the desktop's event loop.

Since #389 the terminal belongs to the shell `/bin/sh.elf` when the boot disk
has a KOS64DATA partition, application windows open over it, and the input
IRQ feeds the desktop directly: see [x86_64-apps.md](x86_64-apps.md). The
kernel monitor below answers when no shell runs (as in `desktop-test`).

```
cmake --build build-x86_64 --target drivers64_tests   # host tests of the pure parts
cmake --build build-x86_64 --target desktop-test      # OVMF: disks, keys, mouse, screen
```

Try it by hand. The boot disk is read-only; `test.img` is a file made by the
test, never a host disk:

```
qemu-system-x86_64 -machine q35 -smp 4 -m 256 -serial stdio \
  -drive if=pflash,format=raw,unit=0,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,unit=1,file=vars.fd \
  -drive file=build-x86_64/x86_64/kos-x86_64-uefi.img,format=raw,if=virtio,snapshot=on
```

## What was 32-bit and is not any more

| Area | i386 kernel | x86-64 kernel |
|---|---|---|
| PCI BARs | a 64-bit BAR is refused unless its upper half is 0 (`virtio_gpu.cpp`: "BAR above 4 GiB") | decoded with its real width; the base can be anywhere in 64 bits (`pci64.hpp`) |
| MMIO | 32-bit physical addresses in the kernel's 4 GiB | the MMIO window (`0xFFFFC00000000000`) maps any physical address, uncached, never over RAM (`kos64_mmio_map`) |
| DMA | buffers below 4 GiB taken for granted | each device has its own mask (`dma64.hpp`); every page is checked against it, and a frame beyond the mask is given back |
| Framebuffer | 32-bit address and pitch from Multiboot1/VBE | the Multiboot2 tag's 64-bit address, mapped through the MMIO window; any pitch (rows are `pitch / 4` pixels) |
| Console text | VGA text or the i386 compositor | the desktop's terminal window, drawn with the shared 8x8 font (`font8x8_basic.cpp`, built for both) |

## PCI (`kernel/include/drivers/x64/pci64.hpp`)

- Configuration mechanism 1 (`0xCF8`/`0xCFC`): every bus, slot and function.
  Functions 1–7 are read only on multifunction devices.
- BARs are sized with the usual all-ones probe. While probing, the
  function's memory and I/O decoding are turned off, so the device never
  answers at a half-written address; the BAR and the command register are
  then restored. A 64-bit BAR takes two slots. A 64-bit BAR in the last
  slot, a type-1 (below 1 MiB) BAR, a misaligned base or a range that wraps
  is reported as unusable.
- **A display controller is never probed.** The firmware's framebuffer is
  being scanned out of its BAR. The kernel names the BAR that holds the
  framebuffer and leaves it alone.
- The capability list walk is bounded, so a loop in the list ends.

## Storage: virtio-blk (`blk64.hpp` + the shared `drivers/virtio/virtio_pci.hpp`)

- The VIRTIO 1.0 modern transport is the same code as the i386 virtio-gpu
  driver's, built unchanged for x86-64.
- Both device ids are accepted: 0x1042 (modern) and 0x1001 (transitional,
  which QEMU's `if=virtio` gives; it carries the modern capabilities too).
- The structures are reached through their BARs wherever the firmware put
  them. Under OVMF, BAR4 is a 64-bit BAR above 4 GiB (`0xc000000000`), so
  this path is the one the test exercises.
- **DMA mask.** `VIRTIO_F_VERSION_1` is required, so the device takes 64-bit
  ring and buffer addresses: mask 64 bits. The table in `dma64.hpp` also
  lists the masks for legacy virtio (44), plain 32-bit PCI masters (32) and
  ISA (24) for the drivers that come next. Pages come from the kernel's
  frame pool, under the kernel lock; the device reaches them by physical
  address (there is no IOMMU), and the kernel uses them through the direct
  map.
- One queue with polled completions: INTx is turned off in the command
  register and no MSI-X vector is set.
- **Writes.** The kernel writes to no disk it does not know:
  - A disk is a *test disk* only if sector 0 starts with `KOS64 TEST DISK`,
    version 1, with a checksum.
  - Its header says how many pattern sectors follow (read and checked),
    whether writes are allowed, and which one scratch sector may be written.
  - `blk::MayWrite` is checked inside the driver's only request path, so any
    other write is refused there. At boot the kernel tries to write sector 0
    of each test disk and must be refused.
  - Every other disk is only read. That includes the boot disk and any real
    disk, which never carries this header.

## Input: PS/2 (`ps2_64.hpp`)

- The i8042 setup:
  - both ports are disabled while it is configured;
  - scancode translation to set 1 is on;
  - the mouse is set to its defaults with streaming on, and the keyboard's
    scanning is on; each of these commands must be acknowledged with 0xFA;
  - then IRQ 1 and IRQ 12 are enabled, and unmasked in the 8259 on the BSP
    together with the cascade.
- The IRQ handler (`kos64_input_irq`, from `interrupts64.cpp` before the EOI)
  decodes the bytes under the kernel lock (bit 5 of the status says the
  mouse) and hands keys, moves and buttons to the desktop (#389; before, a
  ring buffer and the idle loop).
- Keyboard:
  - set-1 make and break codes, E0 prefixes, Pause swallowed whole;
  - Shift, Caps Lock and Ctrl;
  - characters come from the US key positions. Letters and digits are where
    they are on the ES layout too; the shared layouts are not
    ported yet (#389 kept US: [x86_64-apps.md](x86_64-apps.md)).
- Mouse:
  - 3-byte packets; a byte without bit 3 starts no packet, so the stream
    resynchronizes;
  - a packet with an overflow bit set is dropped;
  - movement is 9-bit two's complement, and Y is flipped for the screen.

## The desktop (`kernel/include/graphics/x64_desktop.hpp`)

- What is drawn:
  - a gradient background and a top bar;
  - one terminal window holding the drivers' report and an input line;
  - an arrow pointer, drawn with save-under: moving it restores exactly the
    pixels it covered and redraws nothing else.
- Input:
  - keys type into the input line;
  - Enter runs the line: `help`, `pci`, `disks`, `cpus` and `clear`, or else
    an echo;
  - a left click inside the window makes its title active, outside it
    inactive.
- Everything is also written to the serial line (`KOS64: desktop: …`).
- It needs a 32-bit RGB framebuffer:
  - under OVMF, the GOP mode GRUB keeps (`gfxpayload=keep`);
  - under SeaBIOS, the VBE mode GRUB sets for the Multiboot2 framebuffer tag;
  - with EGA text there is no desktop.

## Tests

`drivers64_tests` runs on the host with ASan and UBSan:

- **PCI:** a simulated configuration space with 32/64-bit and I/O BARs, one
  above 4 GiB, a bridge, a multifunction slot, a function 3 hidden behind a
  single-function slot, a display controller that must not be probed, the
  decoding turned off while probing and restored after, misaligned and
  truncated BARs, a looping capability list, and the list's capacity.
- **DMA:** the masks; pages above 4 GiB refused for a 32-bit device and given
  back; refusal when no frame fits.
- **PS/2:** keys with modifiers, E0 and Pause; mouse signs, resync and
  overflow; 300000 random bytes for each.
- **virtio-blk and the test disk:** configuration parsing; ranges; every
  header byte changed (all refused); scratch sectors over the pattern,
  sector 0 or past the disk.
- **Desktop:** drawn into a buffer wider than the screen (nothing written
  past the width); typing, Enter, long lines, scrolling; the pointer leaves
  no trace; clamping; focus.

`desktop-test` (`tools/x64_desktop_test.py`) boots the UEFI image in OVMF,
first on q35 with 4 vCPUs, then on pc with 1 vCPU. Besides the boot disk
(snapshot) it attaches three virtio disks, files in a temporary directory:

- a writable test disk;
- a test disk that allows no writes;
- 1 MiB of random bytes, as a foreign (real) disk would hold.

It checks:

- **Serial:**
  - the display controller is named and never probed;
  - all four disks' BARs are mapped and their DMA pages are within the
    64-bit mask;
  - the boot disk and the foreign disk are only read;
  - both test disks' pattern sectors match;
  - both writes to sector 0 are refused;
  - the scratch sector is written and read back;
  - both PS/2 devices acknowledged their commands.
- **Screen (QMP `screendump`):**
  - the bar, the active title and the pointer are on the screen;
  - typing `help` + Enter (QMP `send-key`) puts the answer in the window;
    `disks` lists the four disks;
  - mouse moves (QMP `input-send-event rel`) move the pointer, with the old
    pixels restored;
  - a click outside the window turns the title inactive, a click inside
    active again.
- **Disks afterwards:**
  - the foreign disk and the locked test disk are byte for byte unchanged;
  - on the writable test disk only sector 100 changed, and it holds the nonce
    the kernel printed.

`boot-test` (SeaBIOS) also checks the PCI scan, the PS/2 setup and the
desktop on GRUB's VBE framebuffer.

A mutation test: with the write guard in the driver removed, the kernel
reports the write to sector 0 as `FAIL` and `desktop-test` stops.

## Devices tested

Only emulated devices in QEMU 8.2 (TCG), firmware OVMF (edk2, Ubuntu 24.04
`OVMF_CODE_4M.fd`) and SeaBIOS. **No physical machine was tested, and no
physical disk was attached or written.**

| Device | Machine | Driven |
|---|---|---|
| Intel Q35/ICH9 host bridge, LPC (8086:29c0, 8086:2918) | q35 | enumerated |
| Intel i440FX/PIIX3 (8086:1237, 8086:7000, 8086:7010 IDE, 8086:7113) | pc | enumerated |
| QEMU standard VGA (1234:1111), OVMF GOP / GRUB VBE framebuffer 1280x800x32 | both | framebuffer only (BARs never probed) |
| virtio-blk-pci transitional (1af4:1001), modern interface, BAR4 64-bit above 4 GiB | both | read; written only on test disks' scratch sector |
| i8042 PS/2 keyboard and mouse | both | IRQ 1 / IRQ 12, input to the desktop |
| Intel e1000e (8086:10d3), e1000 (8086:100e), ICH9 AHCI (8086:2922), ICH9 SMBus (8086:2930) | q35 / pc | enumerated only |

New physical drivers (AHCI, NVMe, USB HID, xHCI, native GPUs) are out of
scope for #388.
