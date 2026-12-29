# Ring 3 hardware inventory (#333)

Tracker #327. One typed, read-only and versioned view of the hardware that
System Info (#334) and `lshw` (#335) share. It unifies what the kernel
already collected at boot: SMBIOS (#328, #329), firmware and boot mode
(#330), PCI devices (#331) and disks (#332). Header: `kos/hw_inventory.h`.
Pure builder: `kernel/include/hwinfo/inventory_view.hpp`.

## The call

`KOS_SC_HW_INVENTORY` (113) reads one record. `ebx` points to a
`kos_hw_record_t` (544 bytes), `ecx` is its size and `edx` must be 0. The
caller fills `size`, `version` (`KOS_HW_INVENTORY_VERSION`, 1), `section`,
`index` and `flags`; the kernel copies the whole record in, checks it, fills
the rest and copies the whole record back.

```c
#include <kos/hw_inventory.h>
kos_hw_record_t r = {0};
r.size = sizeof r; r.version = KOS_HW_INVENTORY_VERSION;
r.section = KOS_HW_SUMMARY; r.index = 0;
if (kos_hw_query(&r) == KOS_SC_OK) { /* r.u.summary.count[KOS_HW_MEMORY] slots... */ }
```

| Result | When |
|---|---|
| `KOS_SC_OK` | the record was filled |
| `KOS_SC_E_ARGUMENT` | wrong size, `edx` not 0, unknown section or flag |
| `KOS_SC_E_VERSION` | another record version |
| `KOS_SC_E_NOT_FOUND` | `index` is not below the section's count |
| `KOS_SC_E_ADDRESS` | the record is not readable and writable user memory |

On an error nothing is copied back. Whatever the caller left in the record
past the request is overwritten: a record never carries anything from a
previous call or from the caller.

Copies go through `uaccess` (validated user ranges, at most 4 KiB). Records
contain values and fixed-size strings only: no kernel or physical addresses
(the SMBIOS entry point and table addresses stay in the kernel), no handles,
no pointers to driver names (the names are copied as text). The call runs on
CPU 0, where drivers update the PCI inventory; the browser's isolated
renderer cannot make it.

## Sections

| Section | Count | Contents | Sources |
|---|---|---|---|
| `SUMMARY` | 1 | items per section, state of each section, SMBIOS status and version, installed memory | all |
| `SYSTEM` | 0–1 | manufacturer, product, version, SKU, family; **serial, UUID** | SMBIOS type 1 |
| `BOARD` | 0–4 | manufacturer, product, version, location, type; **serial, asset tag** | type 2 |
| `CHASSIS` | 0–2 | manufacturer, version, SKU, type, lock; **serial, asset tag** | type 3 |
| `MEMORY` | 0–32 | one per slot, empty ones included: locator, bank, manufacturer, part, size, type, form factor, speeds, width; **serial, asset tag** | type 17 |
| `FIRMWARE` | 1 | BIOS vendor, version, date, release, ROM size, UEFI support; boot mode, Secure Boot, virtualization and its evidence | type 0, the boot loader, CPUID |
| `PCI` | 0–96 | address, IDs, subsystem, class, category, names, bound driver and state, link, virtual origin | PCI configuration space, drivers |
| `DISK` | 0–8 | location, bus, model, firmware, size, sector sizes, LBA48, partitions (up to 4); **serial** | ATA IDENTIFY, sector 0 |
| `VOLUME` | 0–4 | file system, disk index, partition, start, mounted | file system layer |
| `STORAGE_GAP` | 0–8 | storage controllers no driver reads (their disks are not identified) | PCI |

Fields in bold are *identifiers*.

## Every value says where it comes from and how complete it is

- `sources` is a bit mask of `KOS_HW_FROM_*`: SMBIOS, the boot loader,
  CPUID, PCI configuration space, a driver's report, ATA IDENTIFY, sector 0,
  the file system layer.
- `status` is `KOS_HW_COMPLETE` or `KOS_HW_PARTIAL`: a source answered only
  in part. A firmware record without an SMBIOS type 0, or with an unverified
  boot mode (the Multiboot1 text entry gives no firmware signal); a memory
  slot of unknown state; a disk the driver could not identify (ATAPI) or
  whose sector 0 could not be read.
- In the summary, `state[section]` is `OK`, `TRUNCATED` (more items than the
  inventory keeps: PCI past 96 functions, SMBIOS items past the decoder's
  capacity, counted in `smbios_dropped`) or `UNAVAILABLE` (no valid SMBIOS
  table, no type 0...). `smbios` keeps the discovery status (missing, bad
  entry point, out of range...). The summary itself is partial when any
  section is not `OK`.
- Text fields carry a state: `REPORTED`, `GENERIC` (a vendor placeholder
  such as "To Be Filled By O.E.M."), `NOT_REPORTED`, `NOT_APPLICABLE` (an
  empty slot has no manufacturer) or `WITHHELD`. Nothing is invented: a
  field the firmware or the driver did not give stays empty with its state.

## Identifiers: redaction and authorization

Serial numbers, asset tags and UUIDs identify a physical unit; models,
vendors, sizes and PCI IDs identify a model. The summary view has the
latter only.

| Caller | Request | Identifier fields |
|---|---|---|
| any user | no `KOS_HW_WANT_IDENTIFIERS` | `WITHHELD`, empty |
| ordinary user | `KOS_HW_WANT_IDENTIFIERS` | `WITHHELD`, empty, and `KOS_HW_IDS_DENIED` |
| administrator (UID 0) | no `KOS_HW_WANT_IDENTIFIERS` | `WITHHELD`, empty |
| administrator (UID 0) | `KOS_HW_WANT_IDENTIFIERS` | complete, `KOS_HW_IDS_INCLUDED` |

- The kernel decides. "Administrator" is the UID of the calling process,
  from the scheduler's record of it (as for `SELF_IDENTITY`); the request
  carries no identity. A process without a valid identity is not the
  administrator.
- Asking is explicit: the default view of every caller, root included, has
  no identifiers.
- Withholding is not a guess about which strings are identifiers: every
  value of an identifier field is withheld, placeholders included. A field
  with nothing to withhold (not reported, not applicable) keeps its state.
- `result` tells the caller what happened: `IDS_INCLUDED`, `IDS_WITHHELD`
  (some value was left out), `IDS_DENIED` (asked for without being the
  administrator), `CALLER_ADMIN` (an explicit request would be granted: a
  GUI may offer "show serial numbers" only then).
- Text views and exports (#334, #335) are built from these records, so they
  inherit the decision: there is no second path to the identifiers. System
  Info's [Hardware tab](hwinfo-system-info.md) reads them in the kernel with
  the session user's UID, under the same rule.
- The kernel never logs identifiers: the boot log says "serial reported" at
  most. The syscall logs nothing, and it clears its stack copy of the record
  before returning. Shared diagnostics must use the default view.

## Compatibility

`HARDWARE_INFO` (29) and `PCI_ENTRY` (30) stay as they are: `lshw` and
`hardware_info_app` use them today. New readers use this call. A later
record layout gets a new `KOS_HW_INVENTORY_VERSION`; old versions are
refused with `KOS_SC_E_VERSION` rather than filled in a layout the caller
does not expect. `kcc-user` carries the header, so programs compiled inside
KOs can read the inventory.

## Tests

- Host: `kernel/tests/hwinfo/test_inventory_view.cpp` (target
  `hwinfo_tests`, also in CI): validation, the summary and its states, no
  kernel addresses or pointers in a record, every combination of caller and
  request for every section with identifiers, every record type, partial
  sources (no SMBIOS, no disks, truncated PCI, dropped SMBIOS items).
- QEMU: `tools/hwinfo_inventory_test.py` (target `hwinfo-inventory-test`).
  Test serials and a UUID in SMBIOS types 1, 2 and 3 and on a second IDE
  disk; a probe compiled in KOs with `kcc-user` checks the validation and
  every record of every section, as root and as the ordinary account
  `user`: root gets the identifiers only with the explicit request, `user`
  never, with `IDS_DENIED`. No test identifier may appear in the serial log.

```
  HWINV summary system=1 board=1 chassis=1 memory=1 pci=5 disk=4 volume=1 gap=0
  HWINV firmware vendor=SeaBIOS boot=2 status=1
  HWINV ROOT PASS granted=8 withheld=0 denied=0
  HWINV USER PASS granted=0 withheld=5 denied=8
Ring 3 inventory: root explicit grant, ordinary user denied, no identifier in the log: PASS
```
