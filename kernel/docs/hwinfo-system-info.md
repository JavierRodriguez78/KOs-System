# System Info: the Hardware tab (#334)

Tracker #327. The desktop's System Hardware Info window (`builtin:hardware`,
"Hardware Info" in the menu) has a **Hardware** tab next to Overview. It shows
the [hardware inventory](hwinfo-inventory.md) (#333) in six views:

| View | Records | What it shows |
|---|---|---|
| Computer | `SYSTEM`, `CHASSIS` | maker, product, version, family, SKU; chassis maker and type; serial number, UUID, chassis serial and asset tag |
| Board | `BOARD` | maker, product, version, type, location; serial number, asset tag |
| BIOS/UEFI | `FIRMWARE` | vendor, version, release date, BIOS and EC releases, ROM size, UEFI support; boot mode, Secure Boot, virtual machine and its evidence |
| Memory | `MEMORY` | one line per slot: size, type, form factor, speed, maker and part, or "empty" / "state not reported"; serial number |
| Disks | `DISK`, `VOLUME`, `STORAGE_GAP` | model, size, firmware and partition table per ATA position, partitions, serial number; volumes; storage controllers no driver reads |
| PCI | `PCI` | address, name and IDs, driver and its state, link, virtual origin |

Long views are paged with `<` and `>`.

## Same records, same rule

The tab is part of the kernel, so it does not make the syscall. It calls the
function behind it, `kos::hwinfo::QueryInventory`, with the same records and
the same rule: identifiers only for the administrator (the desktop session's
user is UID 0) and only when a record asks for them. The text comes from
`kos/hw_inventory_format.h`, which [`lshw`](hwinfo-lshw.md) (#335) uses too. The tab's
logic (`hwinfo/hardware_tab.hpp`) is pure and tested on the host.

## Every view has data, a reason or an access state

- Data: every line is a field of a record. A field the source did not give
  reads "not reported"; one that does not exist for the item reads "not
  applicable" (an empty slot has no maker). A vendor placeholder reads
  `placeholder ("To Be Filled By O.E.M.")`.
- A reason: a view with no records says why, from the summary record: "not
  available: the firmware has no SMBIOS table" (or the entry point is
  invalid, the table is above 4 GiB, malformed...), "no disk answered on the
  ATA ports this driver reads", and so on.
- `Source` lists where the view's data came from (SMBIOS, boot loader, CPUID,
  PCI configuration, drivers, ATA IDENTIFY, partition table, file system).
  `Status` appears when a record is partial ("partial: see the fields marked
  not verified" for a boot mode the loader did not give) or a section was
  truncated.
- Hidden is not missing: a withheld identifier reads "hidden (reveal to
  show)" for an administrator and "hidden (administrator only)" for anyone
  else. `Identifiers` says what can be done about it. A view with no
  identifier to hide has no such line.

## Reveal, copy and hide

| Button | What it does |
|---|---|
| Copy summary | copies every view, without identifiers: the records are read without asking for them, and the lines of hidden values are left out |
| Reveal IDs | only for an administrator: shows the identifiers for 60 s at most |
| Hide IDs | hides them again at once |
| Copy IDs | only while revealed: copies the identifiers, one per line; the kernel checks the user again |

Identifiers are also hidden again when the view or the tab changes, and
after 60 s. An ordinary user who presses Reveal IDs gets "Only an
administrator can reveal identifiers"; the button is drawn disabled.

The tab never blocks: records are read from memory captured at boot (PCI
link state is the only value that changes), a view at a time, when it is
shown and every 1.5 s.

## The clipboard

KOs had no clipboard; this adds a minimal one for the desktop
(`ui/clipboard.hpp`, pure part `ui/clipboard_store.hpp`):

- one text of up to 4 KiB, owned by the user logged in when it was copied;
  another user never reads it, and logging in or out empties it;
- a copy of identifiers is *sensitive*: it is wiped 60 s after the copy;
- **Ctrl+V** (Ctrl+Shift+V gives the same key) at a terminal's command line
  pastes it as one line: line breaks and tabs become spaces and other control
  bytes are dropped, so a paste never presses Enter or sends a control key.
  It goes into the line being edited, cut at the line's length; while a
  program runs, Ctrl+V is that program's key as before.

The kernel never logs what is copied; the copy buffer of the tab is wiped
after each copy.

## Tests

- Host: `kernel/tests/hwinfo/test_hardware_tab.cpp` (target `hwinfo_tests`,
  also in CI): the C names match the kernel's for all 256 codes, units, every
  view for an ordinary user and for an administrator, absent sections
  explained, the summary without any identifier for both, the identifiers
  text only for the administrator, the clipboard (owner, expiry, wrap of the
  uptime, size) and pasting as one line.
- QEMU: `tools/hwinfo_tab_test.py` (target `hwinfo-tab-test`): the desktop
  with test identifiers in SMBIOS and the window started at login, as root.
  Every view has data and a source; the serial number and UUID are hidden;
  Copy summary then Ctrl+V in the terminal pastes the summary without them;
  Reveal IDs shows them, Copy IDs then Ctrl+V pastes them; Hide IDs and a
  change of view hide them; none reaches the serial log. The ordinary user's
  side is covered by the host tests and by the Ring 3 test of #333.
