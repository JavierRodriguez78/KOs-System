# Hardware inventory

Tracker #327: a read-only hardware inventory with one source for System Info
and `lshw`. This page grows with each step; it starts with SMBIOS discovery.

## SMBIOS tables (#328)

The firmware describes the machine (vendor, board, chassis, memory slots…)
in the SMBIOS structure table. The kernel finds it once at boot, validates
it and keeps its own copy; nothing else reads firmware memory afterwards and
nothing is ever written to it.

### Where the table comes from

| Boot path | Firmware | Where the entry point is looked for |
|---|---|---|
| GRUB `i386-pc`, Multiboot1 | BIOS (assumed: only the BIOS GRUB produces it here) | 16-byte boundaries of 0xF0000–0xFFFFF |
| GRUB `i386-pc`, Multiboot2 without EFI tags | BIOS | same scan |
| Multiboot2 with an EFI system table (tags 11/12) or kept boot services (18) | UEFI | the EFI configuration table: SMBIOS 3 GUID first, then SMBIOS 2 |

The ISO is built with the BIOS GRUB only, so the UEFI row is not reached by
any image we ship today. It is implemented and covered by host tests with
synthetic EFI32 and EFI64 system tables, ready for an EFI boot (#382). Under
UEFI the BIOS area is not scanned: it is not guaranteed to hold anything.

When both a 3.x (`_SM3_`) and a 2.x (`_SM_`) entry point are present, 3.x
wins. A valid 2.x entry point still wins over a broken 3.x one.

### Validation

- Entry points: anchor, length (0x1F, or 0x1E as SMBIOS 2.1 firmware often
  advertised), checksum, the `_DMI_` intermediate checksum (2.x), entry
  revision 1 (3.x), version, non-zero table address and length.
- Range: the table's physical range must end below 4 GiB. A 3.x table (64-bit
  address) at or above 4 GiB, or a range that wraps, is **rejected**, never
  truncated to 32 bits. Same for an EFI system or configuration table.
- Size: at most 64 KiB is copied (`kMaxTable`); larger tables are refused.
- Structures: each header must be at least 4 bytes and fit, and each string
  set must end with two NULs inside the table. A 3.x table must reach the
  end-of-table structure (type 127) or end exactly at its maximum size;
  padding after type 127 is ignored. A 2.x table ends at its length.
- Strings (for the decoders that follow): 1-based index, bounded, printable
  ASCII kept and other bytes shown as `?`, trailing spaces dropped.

### Reading the memory

`CaptureSmbios` runs in `InitCore`, right after the ACPI processor count and
before the other CPUs start. Low memory and the first 64 MiB are already
identity mapped. Pages above that (SeaBIOS moves a large table to the top of
RAM) are mapped **Present only** (read-only, supervisor) for the copy and
unmapped straight after. A page already mapped to something else, or a
reserved window, makes the read fail: the status says "not readable".

### Outcome

The boot always continues. One line goes to the log, with no strings,
serial numbers or UUIDs:

```
SMBIOS: 2.8 (BIOS, F0000-FFFFF scan, entry 0xf52d0), table 0xf52f0 388 bytes, 9 structures
SMBIOS: missing (BIOS, F0000-FFFFF scan)
SMBIOS: above 4 GiB, not mappable on i386 (UEFI, EFI configuration table)
```

| Status | Meaning |
|---|---|
| valid | table copied and walked |
| missing | no entry point (or no SMBIOS GUID under UEFI) |
| invalid entry point | anchor found but checksum, length or version wrong |
| above 4 GiB, not mappable on i386 | table or EFI table out of range |
| table too large | over 64 KiB |
| not readable | the range could not be mapped for reading |
| malformed structure table | a structure or string set does not fit |

`kos::hwinfo::SmbiosResult()` and `SmbiosTable()`
(`kernel/include/hwinfo/smbios_store.hpp`) give the outcome and the copy.
The parser itself is `kernel/include/hwinfo/smbios.hpp`: pure, reading
memory through a `Reader`, so the same code runs in the host tests.

### Tests

- Host: `cmake --build build --target hwinfo_tests`
  (`kernel/tests/hwinfo/test_smbios.cpp`, ASan/UBSan; also in CI). Synthetic
  2.x/3.x entry points, both present, bad checksums, lengths and revisions,
  missing and unreadable memory, tables above 4 GiB, wrapping or too large,
  malformed structures and strings, BIOS/UEFI from Multiboot, EFI32/EFI64
  configuration tables.
- QEMU: `cmake --build build --target hwinfo-smbios-test`
  (`tools/hwinfo_smbios_test.py ISO`). SeaBIOS with `smbios-entry-point-type`
  32 and 64, 128 MiB and 1 GiB, 1 and 4 vCPUs, and 4 KiB of OEM strings that
  move the table above 64 MiB. Each boot must log a valid table and complete.
