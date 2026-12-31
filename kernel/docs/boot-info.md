# Boot information and the 64-bit physical map (#381)

Third step of the x86-64 port (tracker #378). One versioned record says what
the loader told the kernel; both kernels build it from the boot they already
have (BIOS GRUB, Multiboot1 or Multiboot2). The UEFI boot (#382) is GRUB
x86_64-efi with Multiboot2, so it fills the same record through the same
parser ([x86_64-uefi.md](x86_64-uefi.md)).

Code: `kernel/include/boot/boot_info.hpp` (pure, header only). Tests:
`kernel/tests/boot/test_boot_info.cpp` (target `boot_info_tests` in both
profiles, and in CI).

## The record

`kos::boot::BootInfo`, `version = 1`, `size = sizeof(BootInfo)`; a consumer
checks `Compatible()` before reading a record it did not build.

| Field | Content |
|---|---|
| `loader`, `source`, `status` | Multiboot1/2; firmware map, basic fields only, or none; valid / partial / missing / invalid |
| `firmware` | the loader's signal, as #330 reads it: UEFI when Multiboot2 carries an EFI system table (tags 11/12) or kept Boot Services (18), BIOS otherwise; Multiboot1: not signalled |
| `efi` | EFI system table (32/64-bit), `boot_services` (tag 18: still running), the firmware's own map (tag 17): descriptors and free bytes (loader, boot services, conventional) |
| `raw[]` | ranges as given plus the kernel's reservations, unordered, may overlap (≤ 128) |
| `map[]` | the normalized map (≤ 765: 255 pieces, each usable one split in up to 3 by whole pages) |
| `module[]` | start, end and name of each boot module (≤ 16) |
| `framebuffer` | address (64-bit), pitch, width, height, bpp, kind |
| `acpi` | the loader's RSDP copy (Multiboot2 tags 14/15), revision, RSDT/XSDT addresses (not validated here) |
| `cmdline`, `loader_name` | copied, non-printable bytes as `?` |
| counters | `rejected_ranges` (overflow), `dropped_ranges`, `dropped_modules`, `cmdline_truncated` |

Everything is copied while the loader's memory is still intact; nothing reads
it afterwards.

## Rules

- **64-bit addresses, never truncated.** A range whose end would pass 2^64 is
  rejected and counted; a range ending exactly below 2^64 is kept. Ranges
  above 4 GiB stay in the map; a consumer that cannot address them skips
  them itself (the i386 PMM logs how much it leaves).
- **Bounded parsing.** The Multiboot2 block must be 8-byte aligned, its total
  size a multiple of 8, ≤ 1 MiB and equal to the first word; each tag must
  fit; exactly one memory map with stride ≥ 24 and a multiple of the
  payload; the end tag last. Anything else makes the record `invalid`: no
  range at all, nothing allocated. Multiboot1 entries are length-prefixed and
  bounded the same way.
- **Reservations.** The kernel image (linker symbols), the information block,
  each module, the framebuffer and the first MiB are added as reserved ranges
  of their own type.
- **Normalization.** Boundaries are sorted; each piece takes the
  highest-priority type covering it: *bad RAM > kernel > module >
  framebuffer > boot information > low memory > ACPI NVS > reserved > ACPI
  reclaimable > usable*. Gaps (memory no one described) are absent, never
  usable. Adjacent pieces of the same type merge. Usable ranges are cut to
  whole pages; the cut-off bytes become reserved.
- **Incomplete information.** Without a firmware map, the basic fields give
  at most `[0, mem_lower)` and `[1 MiB, 1 MiB + mem_upper)`. With no memory
  information, or no usable range, the status is `missing` and nothing can be
  allocated.

## Early frame allocator

`EarlyFrames` hands out whole usable pages of the normalized map, lowest
first, below a limit the caller can address; never page 0, never a byte of
any other type. No free: the real allocator takes over from the same map.
The tests drain it on every map and check each frame against the raw ranges
(every reserved range of every type), and that it hands out exactly all the
usable pages below the limit.

## Who uses it

- **x86-64** (`kernel/arch/x86_64/boot_info64.cpp`): builds the record from
  Multiboot2, prints it on COM1 (map, modules, framebuffer, ACPI), takes 256
  frames below 1 GiB, checks each against the map and the kernel image and
  writes to it. `missing` or `invalid` stops the boot with a message.
- **i386** (`kernel/src/memory/pmm.cpp`): keeps its allocator and its own
  checks, builds the same record in `PMM::Init` and withdraws any frame the
  record reserves, logging
  `PMM: boot information v1 valid, … usable N MiB (M MiB above 4 GiB, not addressed by i386); K reserved frames withdrawn`
  (K is 0 on every boot tested: both agree). The i386 boot keeps its
  firmware: nothing changes for BIOS/GRUB.

## Tests

| Case | Checks |
|---|---|
| QEMU-like map | kernel, module, framebuffer, ACPI 2.0 copy, the PCI hole absent, 1 GiB above 4 GiB kept |
| overlapping, unordered | reserved, bad RAM, ACPI inside usable win, duplicated entries |
| partial pages, overflow | page cuts; a range wrapping 2^64 rejected and counted, one ending below it kept |
| incomplete | basic fields only, no information, no usable RAM, unknown loader |
| malformed | 8 broken blocks refused with nothing allocated |
| capacity | 200 ranges and 20 modules: counted, status partial |
| Multiboot1 | map, modules, command line, above 4 GiB, a map past readable memory |
| random | 400 random maps: normalization invariants and the allocator |

In QEMU, `tools/x64_boot_test.py` (#380) boots the x86-64 kernel with 5 GiB
and two GRUB modules: usable RAM above 4 GiB in the map, the kernel and both
modules reserved, the map sorted and disjoint, early frames all usable.

## Limits

- Capacities: 128 raw ranges, 16 modules, 256-byte command line, 1 MiB
  information block. Over them, counted and `partial`.
- The information block stays reserved (it is small; releasing it after the
  copy is a later optimization).
- Multiboot1 carries no ACPI pointer: ACPI is then found by the existing
  BIOS scan (i386), not by this record.
- The x86-64 kernel maps only the first 1 GiB today, so its early frames come
  from there; the whole map is available to the virtual memory of #383.
