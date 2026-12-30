# lshw and the hardware inventory (#335)

Tracker #327. `lshw` is a Ring 3 applet in `/bin`. It keeps its classic
report (CPU, physical memory, the boot PCI list). After that report it adds the
[hardware inventory](hwinfo-inventory.md) (#333). It shows the inventory in the
same views and the same wording as System Info's
[Hardware tab](hwinfo-system-info.md) (#334). Both use
`kos/hw_inventory_format.h`.

```
lshw [-s SECTIONS] [--json] [--serials] [-h]
```

| Command | Prints |
|---|---|
| `lshw` | the classic report, then one line per view: computer and board maker/product, firmware vendor/version and boot mode, memory slots and total, drives/volumes/unread controllers, PCI functions with a driver. No identifier, and no identifier is asked for |
| `lshw -s firmware` | those views in detail, comma separated: `cpu` (the classic report), `computer`, `board`, `firmware`, `memory`, `disks`, `pci`, `all` |
| `lshw --json` | every view as one JSON object, or only the views `-s` names (`cpu` is text only) |
| `lshw --serials` | details with serial numbers, UUIDs and asset tags, **for root only** |
| `lshw -h` | help |

`hardware_info_app` and `lscpu` keep their output.

## Text

Each view in detail is the Hardware tab's view: a `== Computer ==`
heading, then sub-headings when a view has several sections (System and
Chassis; Disks, Volumes and Storage controllers), then `  Label: value`
lines.
- `Source:` lists where the data came from.
- `Status:` says why a section is partial or truncated, or why it has no
  records ("not available: the firmware has no SMBIOS table", "no disk
  answered on the ATA ports this driver reads").
- `Identifiers:` says whether identifiers are shown and how to get them.

Every line fits the 80-column text console except long PCI names. The
desktop terminal shows the same output.

## Serial numbers

Identifiers are hidden by default for everyone:
- root sees "hidden (lshw --serials shows it)";
- anyone else sees "hidden (administrator only)".

`--serials` sets `KOS_HW_WANT_IDENTIFIERS` on the records that hold
identifiers. The kernel grants them to UID 0 only. For anyone else it
withholds them and marks the request denied. lshw then prints `lshw:
serial numbers and UUIDs withheld: only root can read them` and exits with
3. lshw cannot show what a record withheld. Identifiers never go to the
serial log.

## JSON

```json
{"format":"kos-lshw","version":1,"inventory_version":1,
 "caller":"administrator","serials_requested":false,
 "views":[{"key":"computer","name":"Computer","sections":[
   {"key":"system","name":"System","state":"ok","reason":null,
    "records":[{"index":0,"status":"complete","fields":[
      {"label":"Manufacturer","value":"KOs Test Labs"},
      {"label":"Serial number","value":"hidden (lshw --serials shows it)"}]}],
    "sources":["SMBIOS"],"status":null,
    "identifiers":"hidden: lshw --serials shows them"}]}],
 "warning":null}
```

- One object on one line. `version` is this layout's version; a
  change that drops or renames keys raises it.
- `caller`: `administrator` or `user`, as the kernel decided.
- `state`: the section's state in the inventory (`ok`, `truncated`,
  `unavailable`). `reason`: why it has no records, or null.
- `records[].status`: `complete`, `partial` or `not available`. `fields`:
  the lines of the Hardware tab, in order, with the same text. The host
  test checks that they are the same lines.
- `status`, `identifiers`: as in the text, or null.
- `warning`: set when `--serials` was refused.
- A kernel with no inventory gives
  `{"format":"kos-lshw","version":1,"error":"...","code":-N}` and exit 1.
- Strings are escaped: `"` and `\` with a backslash, and every byte
  outside printable ASCII as `\u00XX`. The output is valid JSON whatever
  the firmware wrote. A consumer that needs the original byte reads it back
  from `\u00XX`.

## Exit status

| Code | Meaning |
|---|---|
| 0 | done |
| 1 | the kernel gave no inventory (the classic report still printed), or the console failed |
| 2 | usage: unknown option or section, `-s` without a list, `--json` with `cpu` |
| 3 | `--serials` was refused: the caller is not root |

The shell prints a non-zero code as `[Ring 3 program finished with code N]`.

## Code and tests

- `kernel/user/lshw_report.h`: the overview, the text, the JSON and the
  parsing of `-s`. It is plain C, given a query and an output. `hello.c`
  (the embedded applets) passes `kos_hw_query` and the console.
- `kos/hw_inventory_format.h`: the views (`kos_hw_view_*`), the section
  states and the record text, shared with the Hardware tab.
- Host: `kernel/tests/hwinfo/test_lshw_report.cpp` (`hwinfo_tests`, CI).
  - Text for a user and for root, with and without `--serials`.
  - For every view and both callers, the JSON parses and its label/value
    pairs are exactly the Hardware tab's lines.
  - A firmware string with quotes and bytes outside ASCII.
  - Partial sources, no inventory, a failing console.
  - The overview never asks for identifiers.
  - Lists for `-s`.
- QEMU: `tools/hwinfo_lshw_test.py` (target `hwinfo-lshw-test`, text
  console, test serials in SMBIOS).
  - Plain lshw keeps the classic lines and adds a line per view.
  - As root, `-s` hides identifiers and `--serials` shows them.
  - Every view's `--json` parses with Python.
  - Unknown sections and options exit 2.
  - The user's `--serials` exits 3 with the identifiers hidden in text and
    in JSON.
  - No identifier reaches the serial log.

  `tools/hwinfo_tab_test.py` also runs `lshw` and `lshw -s computer
  --serials` in the desktop terminal.
