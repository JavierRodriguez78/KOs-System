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

## Decoding the table (#329)

`kernel/include/hwinfo/smbios_decode.hpp` turns the copy into an
`Inventory`; the kernel decodes it right after the capture
(`kos::hwinfo::SmbiosInventory()`). SPD (the memory modules' own EEPROM) is
not read: only what the firmware reports.

| Type | Fields |
|---|---|
| 1 System | manufacturer, product, version, serial, UUID, SKU, family |
| 2 Baseboard (up to 4) | manufacturer, product, version, serial, asset tag, location in chassis, board type |
| 3 Chassis (up to 2) | manufacturer, type and lock, version, serial, asset tag, SKU (after the contained elements) |
| 17 Memory device (up to 32) | slot state, size, locator, bank, form factor, type, type detail, speed and configured speed (extended 3.3 speeds too), data width, manufacturer, serial, asset tag, part number, soldered |

Items beyond those limits are counted in `dropped`, not decoded.

### Every field says what it is

| State | When |
|---|---|
| reported | a real value |
| placeholder | a vendor filler: "To Be Filled By O.E.M.", "Default string", "System Serial Number", "0123456789", "00000000", "None", "N/A"… (compared without case, spaces, dots or dashes) |
| not reported | string index 0, an index past the string set, a field newer than the structure's SMBIOS version, or an "Unknown" code |
| not applicable | the field cannot exist: an empty slot has no manufacturer, serial, asset tag, part number or speed |

Memory slots are **installed** (size known), **empty** (size 0) or
**unknown** (size 0xFFFF). Sizes follow the KiB granularity bit and the
extended size (0x7FFF). Chip, row of chips, TSOP and die form factors are
counted as **soldered** RAM.

### UUID byte order

From SMBIOS 2.6 the first three UUID fields are stored little-endian; older
tables store them in network order. `ReadUuid` uses the table's version, so
the same 16 bytes print as `00112233-4455-…` under 2.6+ and `33221100-5544-…`
under 2.5. All 00 (absent) and all FF (not set) are "not reported".

### Privacy

Serial numbers, asset tags and the UUID are decoded but never logged. The
boot log gets one summary line with models and sizes only:

```
SMBIOS: system QEMU / Standard PC (i440FX + PIIX, 1996); 0 board(s); chassis Other; memory devices 1: 1 installed (0 soldered), 0 empty, 0 unknown, 256 MiB
```

Ring 3 access with redaction and authorization is #333.

### Tests

- Host (`hwinfo_tests`, `kernel/tests/hwinfo/test_smbios_decode.cpp`):
  UUID order across versions, absent UUIDs, SMBIOS 2.0/2.1 short structures,
  placeholder and dangling strings, several boards, chassis SKU, installed,
  empty, unknown, soldered, KiB-granular and extended-size modules,
  extended speeds, capacity limits and re-decoding.
- QEMU (`hwinfo-smbios-test`): QEMU's defaults, and types 1–3 set with
  `-smbios` plus three type 17 structures injected with `-smbios file=` (a
  DIMM, an empty slot and soldered LPDDR4). The summary must match and no
  serial or asset tag may appear in the log.

## Firmware, boot mode, Secure Boot and virtualization (#330)

`kernel/include/hwinfo/smbios_firmware.hpp` builds a `FirmwareInfo` from
three separate sources and never lets one stand in for another
(`kos::hwinfo::FirmwareInformation()`). Nothing is written to firmware.

| Item | Source | Values |
|---|---|---|
| Firmware vendor, version, release date, ROM size, release and EC numbers | SMBIOS type 0 | as reported; the date also as YYYY-MM-DD when it parses (`MM/DD/YYYY`, or `MM/DD/YY` = 19YY) |
| UEFI support | type 0 characteristics, extension byte 2 bit 3 | advertised / not advertised / not reported. A **capability** of the board, not how this boot happened |
| Boot mode | the boot loader: Multiboot2 EFI tags (11, 12, 18) | BIOS (Multiboot2, no EFI tags) / UEFI / not verified (Multiboot1 has no firmware signal) |
| Secure Boot | boot mode | not applicable under BIOS; **not available** under UEFI (the `SecureBoot` variable needs EFI runtime services, which this i386 kernel does not call); not verified otherwise. Never inferred from the board |
| Virtual machine | CPUID.1:ECX[31] with the 0x40000000 signature, or type 0's "system is a virtual machine" flag | yes (and which evidence) / **no evidence**. Without evidence it never says "physical" |

Without an SMBIOS table (or without type 0) the boot mode, Secure Boot and
virtualization are still reported; the firmware fields are "not reported".

Boot log:

```
Firmware: SeaBIOS 1.16.3-debian-1.16.3-2 (2014-04-01); UEFI support not advertised; boot mode BIOS (Multiboot2, no EFI tags); Secure Boot not applicable; virtual machine yes (CPUID QEMU (TCG))
```

### Tests

- Host (`hwinfo_tests`, `kernel/tests/hwinfo/test_smbios_firmware.cpp`):
  type 0 fields across versions (2.0 without extension bytes, extended ROM
  size), placeholder and unparsable values, release dates, boot mode from
  the loader even when the board advertises the opposite, Multiboot1, no
  table, Secure Boot states, CPUID and SMBIOS evidence, unknown signatures.
- QEMU (`hwinfo-smbios-test`): SeaBIOS's own type 0; a type 0 advertising
  UEFI on a BIOS boot with a CPUID hypervisor (boot mode stays BIOS); and a
  type 0 without strings or extension bytes on `qemu32,hypervisor=off`
  (everything "not reported", virtualization "no evidence"). A UEFI boot
  cannot be tested in QEMU until there is an EFI image (#382).
