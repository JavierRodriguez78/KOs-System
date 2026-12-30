# Validating the hardware inventory (#336)

Last step of tracker #327. One command runs every check of the series and
writes a report; this page says what each source is validated against, what
is not validated, and how to check a real PC.

## Running the matrix

```
cmake --build build --target hwinfo-matrix          # host tests + every QEMU scenario
python3 -B tools/hwinfo_matrix.py --host-only       # host tests only (seconds)
python3 -B tools/hwinfo_matrix.py --only qemu-lshw,qemu-gui
```

The report is `build/hwinfo-matrix/matrix.md` (and `matrix.json`), one row
per check with its outcome, time and last lines, plus the full output of
each row. Rows that cannot run here are listed as **open** with the reason;
they never count as passed. Exit status 0 means every row that ran passed.

| Row | What it checks |
|---|---|
| `host-*` | every `kernel/tests/hwinfo/test_*.cpp`, built with ASan/UBSan |
| `host-inventory_matrix` | the coherence matrix below |
| `qemu-smbios` | 2.x and 3.x entry points, a table moved to the top of RAM (128 MiB and 1 GiB), types 1/2/3/17 with an empty slot and soldered memory, type 0 with and without strings, hypervisor evidence on and off; 1 and 4 vCPU |
| `qemu-pci` | display, network and audio functions with a driver, with a scaffold driver, without one; nameless vendor/device; 1 and 4 vCPU |
| `qemu-disks` | two identified disks, an MBR partition past the end, AHCI/virtio-blk/NVMe controllers not read, a blank disk, no disk; the second disk byte-for-byte unchanged |
| `qemu-record` | the Ring 3 record: root with and without the request, the ordinary account denied, ABI validation |
| `qemu-lshw` | lshw in the text console: overview, `-s`, `--serials`, `--json`, the ordinary account |
| `qemu-gui` | the Hardware tab: every view, hidden identifiers, copy and paste, reveal/hide, lshw in the desktop terminal |

The QEMU scenarios use test identifiers only (`KOS…` strings set with
`-smbios` and the disks' `serial=` property), and each fails if one reaches
the serial log. Screenshots (`hwinfo_tab_test.py ISO SEED SHOTS`) show the same test
values, never a real serial number.

## Coherence: one inventory, three outputs

`test_inventory_matrix.cpp` builds each machine from **raw SMBIOS bytes** and
takes it the kernel's whole way: `WalkTable` → `Decode` → `DecodeFirmware` →
the Ring 3 record (`view::Query`) → the Hardware tab (`tab::Build`) and lshw
(text and JSON). For every machine, caller (user, administrator) and request
(identifiers or not), view by view:

- the tab's lines and lshw's text are the same labels and values in the same
  order, headings included;
- lshw's JSON has the same label/value fields;
- the tab never runs out of lines (it would hide what lshw shows);
- every view has data or an explanation;
- identifiers appear only for an administrator who asked, the copied summary
  never has one, and "Copy IDs" is empty for a user;
- `lshw --serials` exits 3 only for a user.

Two things are worded differently on purpose and are not compared: how to
reveal identifiers ("press Reveal IDs" / "lshw --serials shows them") and the
"Identifiers" access line that says so.

| Machine | Exercises |
|---|---|
| QEMU BIOS guest | SeaBIOS type 0 with the VM flag, CPUID hypervisor, one DIMM, a disk and a CD-ROM, no board structure |
| UEFI desktop | UEFI boot, UEFI-capable type 0, no hypervisor; 8 slots: 3 DIMMs, 3 empty, soldered memory, one of unknown size; GPT, MBR and blank disks, a device without identity, an AHCI controller not read |
| sparse firmware | type 0 without strings, OEM placeholders, no board or chassis, Multiboot1 (boot mode not verified), no disk |
| overflow | 6 boards, 3 chassis, 40 memory devices: the inventory keeps 4, 2 and 32 and says so; 10 disks offered, 8 kept |
| malformed table | a structure that runs past the end: nothing from the table is shown, disks and PCI still are |
| no SMBIOS | no entry point |
| table above 4 GiB | an SMBIOS 3 table the i386 kernel cannot map, under UEFI |

The matrix found that a section with no data in a view of two sections (the
chassis in Computer) printed its "Status" line without its heading, so the
line read as if the *system* were missing. It now has its heading in both the
tab and lshw.

## Coverage by source

| Source | Host tests | QEMU (BIOS) | UEFI boot | Real PC |
|---|---|---|---|---|
| SMBIOS entry point, legacy scan | valid, bad checksum/length/version, both kinds, 3.x preferred | `_SM_` and `_SM3_`, F segment and top of RAM | n/a | open |
| SMBIOS entry point, EFI configuration table | EFI32/EFI64 tables, GUID order, above 4 GiB | n/a | **open** (#382) | open |
| Structure table | malformed, oversize, end marker, padding | valid tables only (QEMU builds them) | open | open |
| Types 1, 2, 3 | all fields, placeholders, UUID byte order | `-smbios type=1,2,3` | open | open |
| Type 17 | DIMM, empty, soldered, unknown, extended size/speed, over 32 | injected binary structures | open | open |
| Type 0, boot mode, Secure Boot | dates, ROM size, UEFI flag, VM flag; Multiboot1/2, EFI tags | SeaBIOS's type 0, a UEFI-claiming one on a BIOS boot, one without strings | **open**: Secure Boot is "not available" by design (no EFI runtime calls) | open |
| Virtualization | known and unknown CPUID signatures | TCG with and without the hypervisor bit | open | open: must say "no evidence" |
| PCI | names, subsystems, drivers, links, categories | 9 display, network and audio devices plus the chipset, 1 and 4 vCPU | open | open |
| Disks | IDENTIFY, MBR/GPT/blank/whole-disk, limits | 4 IDE positions, unread controllers, no disk | open | open |
| Ring 3 record, redaction | every section, admin/user, ABI checks | root and `user` in QEMU | open | open |
| Hardware tab, lshw | coherence matrix, clipboard, JSON syntax | text console and desktop | open | open |

## Not validated, and why

- **UEFI boot.** The ISO is built with the BIOS GRUB (`i386-pc`) only, so
  no image we ship reaches the EFI path. That path is host-tested
  (synthetic EFI system tables, the UEFI desktop machine) and waits for an
  EFI image (#382). Secure Boot is reported as "not available on this boot
  path" rather than guessed.
- **A real PC.** No test machine is available to this matrix. The procedure
  below is what to run when one is; until then the report lists it as open.
- **Storage beyond ATA PIO.** AHCI, NVMe, virtio-blk and SCSI disks are not
  identified: their controllers are listed as not read. Disks over 2^28
  sectors are marked (28-bit addressing). GPT entries are not decoded.
- **SMBIOS tables above 4 GiB** (possible on 64-bit UEFI firmware) cannot be
  mapped by the i386 kernel: shown as such, never truncated.
- Only four IDE positions exist, so the disk list cannot overflow in the
  kernel; the host matrix checks the cap of 8 anyway.

## Checking a real PC

Boot the ISO in BIOS (legacy/CSM) mode. Log in as the ordinary account
first, then as root, and record:

1. `lshw` — the overview: CPU, memory, PCI and one line per view.
2. `lshw -s computer,board,firmware,memory,disks,pci` — every view. As
   `user`, serial numbers say "hidden (administrator only)".
3. `lshw --json -s memory` (and the other views) — the shell has no output
   redirection, so copy the screen; the JSON's syntax is checked by the host
   tests, here check that it says what step 2 says.
4. The Hardware tab of System Info: each view must show the same values as
   step 2.
5. Compare with the firmware setup screen and the hardware itself: vendor,
   model, BIOS version and date, number and size of modules, disks, the GPU,
   network and audio devices. "Virtual machine" must say "no evidence".

**Do not publish `--serials` output, "Copy IDs" text or screenshots taken
after Reveal IDs**: they contain the machine's real serial numbers and UUID.
Plain `lshw`, `--json` without `--serials` and the copied summary have none.
Record the outcome as a row: machine model, firmware, what matched, what
did not, and open an issue for each mismatch.
