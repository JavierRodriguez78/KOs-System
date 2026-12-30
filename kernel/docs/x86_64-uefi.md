# x86-64 UEFI image and OVMF boot (#382)

Fourth step of the x86-64 port (tracker #378). The x86-64 kernel boots from a
disk image with an EFI system partition, in OVMF without CSM, through the
same Multiboot2 entry as the BIOS ISO ([x86_64-boot.md](x86_64-boot.md)).
BIOS and the i386 build are unchanged.

```sh
cmake -S . -B build-x86_64 -DKOS_ARCH=x86_64
cmake --build build-x86_64 --target efi-image        # x86_64/kos-x86_64-uefi.img
cmake --build build-x86_64 --target uefi-boot-test   # OVMF, see below
cp /usr/share/OVMF/OVMF_VARS_4M.fd /tmp/vars.fd
qemu-system-x86_64 -machine q35 -m 256 -serial stdio -display none \
  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,file=/tmp/vars.fd \
  -drive file=build-x86_64/x86_64/kos-x86_64-uefi.img,format=raw,if=virtio
```

Packages (Debian/Ubuntu): `grub-efi-amd64-bin` (modules only: no root, no
NVRAM change), `ovmf`, `mtools`, `dosfstools`. `KOS_GRUB_EFI_DIR` points at
another module directory (for example one extracted with `dpkg -x`);
`KOS_OVMF_CODE` / `KOS_OVMF_VARS` at another firmware.

## The image

`tools/x64_efi_image.py`:

| Part | Content |
|---|---|
| GPT | protective MBR without boot code, primary and backup headers and tables, 1 MiB aligned |
| partition 1 | EFI system partition (type `C12A7328-…`), FAT32, 512-byte clusters, label `KOS-ESP`, 64 MiB |
| `/EFI/BOOT/BOOTX64.EFI` | GRUB x86_64-efi from `grub-mkimage`: the removable-media path, so the firmware boots it without an NVRAM entry |
| `/EFI/BOOT/grub.cfg` | `kernel/arch/x86_64/boot/grub-efi.cfg`: serial console, `gfxpayload=keep`, `multiboot2 /EFI/KOS/kos-x86_64.elf` |
| `/EFI/KOS/kos-x86_64.elf` | the same ELF64 as the BIOS ISO |

GRUB's embedded config only finds the ESP by the kernel's path and loads the
menu next to the image. Reproducible: disk and partition GUIDs, the FAT volume
id and all timestamps are fixed (`SOURCE_DATE_EPOCH`, default 2026-01-01), and
directories are made in a fixed order; the test builds the image twice and
compares the bytes. Nothing needs root: `mkfs.fat` and `mtools` on a file,
and the GPT is written by the script (checked with `sgdisk -v`).

## GRUB, not a loader of our own

GRUB x86_64-efi already speaks Multiboot2. It enters the kernel's 32-bit
stage in the same state as the BIOS GRUB, so there is one entry for both
firmwares and nothing EFI-specific in the kernel's assembly. A loader of our
own (a PE/COFF application that calls `ExitBootServices` itself) would only
be needed for something GRUB cannot give; nothing in #378 needs it.

Who does what at the hand-over:

| | |
|---|---|
| Reads the firmware map, ends Boot Services | GRUB (the kernel's header has no tag 7, so GRUB does not keep them) |
| Final memory map | GRUB's Multiboot2 map (tag 6), built from the firmware map; it is the contract's source |
| Cross-check | the firmware's map at `ExitBootServices` (tag 17): the kernel compares its free memory (loader, boot services, conventional) with tag 6's usable RAM and prints `consistent` or `different` |
| ACPI | the RSDP from the EFI configuration table (tag 15 for 2.0+, else 14) |
| Framebuffer | the GOP mode GRUB was using (`gfxpayload=keep`), as tag 8. The kernel's header asks for a framebuffer (tag 5, optional, any mode); the BIOS config sets `gfxpayload=text` so BIOS stays in VGA text |
| Firmware signal | the EFI system table (tag 12) and the absence of tag 18, read by the contract with the rule of #330 |

If a loader leaves Boot Services running (tag 18), the kernel stops with an
error: the firmware would still own memory the map calls usable.

The kernel's serial log in OVMF (q35, 256 MiB):

```
KOS64: boot stage 32-bit
KOS64: stage 64-bit entered
KOS64: long mode verified: EFER 0xd00 CR0 0x80010033 CR4 0x668 CS 0x8
KOS64: boot information v1: Multiboot2, firmware map, status valid; 24 ranges, usable 249 MiB, ...
KOS64: framebuffer 0x80000000 1280x800x32
KOS64: ACPI RSDP 2.0+, XSDT 0xf77d0e8
KOS64: firmware UEFI, EFI64 system table 0xf5ec018, boot services ended by the loader, EFI map 131 descriptors, 255776 KiB free; Secure Boot not verified
KOS64: final map: loader 255776 KiB usable, EFI map 255776 KiB free: consistent
KOS64: early frames: 256 taken below 1 GiB, 0x111000-0x211000, none reserved
KOS64: kernel ready (long mode); halting
```

Under BIOS the same line reads `firmware BIOS; Secure Boot not applicable`.

## The test

`tools/x64_uefi_boot_test.py` (target `uefi-boot-test`, also in CI) boots
with OVMF from pflash, a fresh NVRAM copy each time, the disk as the only
drive (virtio) and `-no-reboot`:

| Case | Checks |
|---|---|
| image | built twice, same bytes; no boot code in the protective MBR |
| q35, 256 MiB, x2 | long mode marker, firmware UEFI (EFI64 table, Boot Services ended), final map consistent with the EFI map, RSDP 2.0, GOP framebuffer, early frames usable, ready |
| pc, 2 vCPU, 2 GiB | the same on i440fx |
| `kos64.selftest=ud2` | #UD diagnosed under UEFI |
| SeaBIOS | the same disk never reaches the kernel, so the passes above came through UEFI |

The host tests of the contract (`boot_info_tests`) cover the EFI tags: 32- and
64-bit system tables, kept Boot Services, an unknown descriptor layout, a
truncated tag, two EFI maps, an overflowing descriptor, and that the
contract's firmware signal matches `hwinfo::smbios::ReadBoot` (#330) on the
same blocks.

## Limits

- Secure Boot is not claimed: GRUB and the kernel are unsigned, the OVMF
  build used has no enrolled keys, and the kernel does not read the
  `SecureBoot` variable (Boot Services are gone, runtime services are not
  used). It reports `not verified`, as #330 does.
- The framebuffer is reported, not drawn on: GOP places it above the 1 GiB
  identity map (0x80000000 in QEMU). Mapping it is the virtual memory of #383.
- The boot information must lie in the first 1 GiB (GRUB puts it low; checked
  with 256 MiB and 2 GiB).
- Only x86-64 UEFI (`BOOTX64.EFI`); no 32-bit UEFI (`BOOTIA32.EFI`).
