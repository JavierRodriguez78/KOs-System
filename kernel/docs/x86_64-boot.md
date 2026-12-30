# x86-64 boot to long mode (#380)

Second step of the x86-64 port (tracker #378), on the build profile of
[arch-profiles.md](arch-profiles.md) (#379). The x86-64 kernel boots from a
BIOS GRUB with Multiboot2, switches to long mode itself and says so on the
serial port before any driver exists.

```
cmake -S . -B build-x86_64 -DKOS_ARCH=x86_64
cmake --build build-x86_64 --target iso          # x86_64/kos-x86_64-bios.iso
cmake --build build-x86_64 --target boot-test    # QEMU x86-64, see below
qemu-system-x86_64 -cdrom build-x86_64/x86_64/kos-x86_64-bios.iso -serial stdio -display none
```

## The path

GRUB's `multiboot2` loads the ELF64 file (linked at 1 MiB) and enters its
entry in **32-bit protected mode**, paging off, `EAX = 0x36d76289`,
`EBX` = the boot information. `kernel/arch/x86_64/boot/entry.S`:

1. **32-bit stage**: opens COM1 (115200 8N1) and prints
   `KOS64: boot stage 32-bit`; keeps EAX/EBX in `.data`.
2. Checks the Multiboot2 magic, CPUID (EFLAGS.ID), long mode (CPUID
   0x80000001 EDX.LM) and PAE. A failure prints the reason on COM1 and on the
   first VGA text line, then `KOS64: halted`.
3. Clears `.bss` (`kos_bss_start`…`kos_bss_end`), so nothing relies on the
   loader zeroing it.
4. Identity maps the first 1 GiB with 2 MiB pages (PML4 → PDPT → PD, in
   `.bss`), enables CR4.PAE, loads CR3, sets EFER.LME, then CR0.PG; loads a
   GDT with a 64-bit code segment (0x08) and data (0x10) and far jumps.
5. **64-bit stage**: reloads the data segments, takes a 16-byte aligned
   16 KiB stack and calls `kos_x86_64_main(magic, info)`.

`kernel64.c` installs **diagnostic traps** for the 32 CPU exceptions
(`boot/traps.S`: vector, error code, RIP, CS, RSP, and CR2 for #PF on COM1,
then halt) and checks what the hardware says, not what the code assumes:

| Check | Source |
|---|---|
| long mode active | EFER.LMA (MSR 0xC0000080 bit 10) |
| paging, PAE | CR0.PG, CR4.PAE |
| 64-bit code segment | CS = 0x08 |
| `.bss` cleared | a `.bss` array reads zero |
| started by Multiboot2 | the magic passed from EAX |

Only then it prints the marker, with the registers:

```
KOS64: boot stage 32-bit
KOS64: stage 64-bit entered
KOS64: long mode verified: EFER 0x500 CR0 0x80000011 CR4 0x20 CS 0x8
KOS64: boot information v1: Multiboot2, firmware map, status valid; 12 ranges, usable 5118 MiB, highest usable end 0x180000000
KOS64: map 0x0-0xb8000 low memory
…
KOS64: map 0x100000000-0x180000000 usable
KOS64: early frames: 256 taken below 1 GiB, 0x112000-0x212000, none reserved
KOS64: command line ""
KOS64: kernel ready (long mode); halting
```

A failed check prints `KOS64: error: …` and `KOS64: halted`. The memory
map, modules, framebuffer and ACPI are then read through the boot
information contract ([boot-info.md](boot-info.md), #381); interrupts, the timer
and the full IDT in #384; the higher-half layout in #383.

## Test

`tools/x64_boot_test.py KERNEL_ELF` (target `boot-test`, also in CI) builds a
GRUB ISO per case and boots it in `qemu-system-x86_64 -no-reboot`, so a
triple fault ends QEMU and fails the case:

| Case | Expected |
|---|---|
| 3 boots in a row, 1 vCPU, 256 MiB | both stages, the marker with LMA/LME, PG/PE, PAE, then "ready" |
| 2 vCPU, 2 GiB | the same |
| `kos64.selftest=ud2` | `exception 6 (#UD invalid opcode)` with a RIP inside the kernel, halted |
| `kos64.selftest=pf` | `exception 14 (#PF page fault)` with `CR2 0x40000000` (past the 1 GiB map), halted |
| `-cpu qemu32` | `this CPU has no long mode (x86-64); use the i386 build`, no 64-bit stage |
| 5 GiB, two GRUB modules | the boot information of #381: usable RAM above 4 GiB, kernel and modules reserved, sorted map |

GRUB's own messages also go to COM1 (`grub.cfg`), so a loader error shows in
the same log. The i386 build is untouched by this step and keeps booting
(its CI and QEMU tests).

## Limits

- This page is the BIOS path (`i386-pc`). The same kernel boots from a UEFI
  disk image too: [x86_64-uefi.md](x86_64-uefi.md) (#382).
- The boot tables map only the first 1 GiB (identity and at KERNEL_VMA); the
  boot information is assumed there (GRUB places it just above the kernel).
  The kernel replaces them with its own address space right after reading
  it: [x86_64-vm.md](x86_64-vm.md) (#383).
- The other vCPUs stay halted by the firmware: SMP is #387.
