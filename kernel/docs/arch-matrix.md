# Architecture matrix: i386 and x86-64 in CI (#390)

The CI checks each architecture at separate levels, on each firmware and
vCPU count it supports in QEMU. A failure says *where* it stopped: it did
not compile, it did not boot, it booted but Ring 3 failed, or the
applications failed. Tracker: #378.

| Architecture | Firmware | vCPU | Compiles | Boots | Ring 3 | Drivers + desktop | Shell, files, window |
|---|---|---:|---|---|---|---|---|
| i386 | BIOS (SeaBIOS) | 1, 4 | image profiles | Ring 3 shards | Ring 3 shards | i386 desktop suites | `/bin` programs in the shards |
| x86-64 | BIOS (SeaBIOS), test ISO | 1, 2, 4 | `check-arch`, `iso` | `boot-test` | `boot-test` (init, 53 checks) | n/a | n/a (no data partition) |
| x86-64 | UEFI (OVMF) | 1, 2, 4 | `efi-image` | `uefi-boot-test` | `uefi-boot-test` | `desktop-test` (q35 4, pc 1) | `apps-test` (q35 4, pc 1) |

## Where it runs

- **x86-64: `.github/workflows/arch-x86_64.yml`.** It is called by
  `ring3.yml` as the job `x86_64`, which the **CI coverage** gate requires
  like the other suites. One runner builds the x86-64 profile once, then:
  1. compile: the kernel (ELF64 checked), the BIOS test ISO, and the UEFI
     image with the KOS64DATA partition and its programs;
  2. host tests of the pure parts: `elf64`, `smp64`, `drivers64`, `heap64`
     and `files64`;
  3. `boot-test`: BIOS, 1, 2 and 4 vCPUs, and the diagnosed faults;
  4. `uefi-boot-test`: OVMF q35 with 1 and 4 vCPUs, pc with 2 vCPUs and
     2 GiB;
  5. `desktop-test` and `apps-test`: OVMF q35 with 4 vCPUs and pc with 1.
- **i386: the Ring 3 shards of `ring3.yml`.** Five shards for each of 1
  and 4 vCPUs boot the i386 images and run their Ring 3 programs. The
  coverage job verifies their receipts as a set (`ci_ring3_shards.py
  verify-all`). The same receipts fill the i386 rows: a shard boots KOs
  and runs its programs, so *boots*, *Ring 3* and *apps* share that
  evidence. No i386 build is duplicated for the matrix.
- **The joined table.** The coverage job joins both into one table in the
  run's summary (`tools/arch_matrix.py report --require i386 x86_64`). It
  fails if a required cell failed or did not run.

## Evidence

- **Ephemeral images.** Every QEMU run boots a temporary copy or a
  `snapshot=on` drive, in a temporary directory. The KOS64DATA partition
  written by `apps-test` is a copy, checked on the host afterwards: the
  files are there, `fsck.fat` is clean, and no sector outside the
  partition changed.
- **Serial logs.** Each x86-64 QEMU run keeps its serial log, the last MiB
  of it. They go in the artifact `arch-matrix-x86_64`, under `serial/`,
  named by firmware, order, machine, vCPUs and memory. A log is kept even
  when the run fails.
- **Firmware versions, from two sources:**
  - *what the kernel saw.* The x86-64 kernel reports its firmware on the
    serial line at boot (`firmware64.cpp`): the UEFI vendor and revision
    from the EFI system table, and the SMBIOS type 0 vendor, version and
    date, read with the decoders of #330. For example:
    ```
    KOS64: firmware: UEFI vendor "Ubuntu distribution of EDK II" revision 0x10000; SMBIOS 3.0 from the EFI configuration table: BIOS "Ubuntu distribution of EDK II" version "2024.02-2ubuntu0.10" date 2026-09-23
    KOS64: firmware: SMBIOS 3.0 from the F0000-FFFFF scan: BIOS "SeaBIOS" version "1.16.3-debian-1.16.3-2" date 2014-04-01
    ```
  - *what the runner had.* The QEMU version, the `ovmf`, `seabios` and
    GRUB package versions, and the sha256 of the OVMF code file
    (`arch_matrix.py host`).

  Both appear under the table.

## The tool

`tools/arch_matrix.py` (tests: `tools/tests/arch_matrix_test.py`, one of
the CI units):

- `record(...)` and `keep_serial(...)` are what the QEMU tests call. Both
  do nothing unless `KOS_ARCH_MATRIX` or `KOS_SERIAL_EVIDENCE_DIR` is set,
  so local runs are unchanged.
- `run --arch A --firmware F --level L -- COMMAND` records a command's exit
  status for every row of A/F. A failing test therefore shows **FAIL** in
  its cells even when it stopped before writing its own records.
- `host` and `report` produce the versions and the table.

To reproduce the x86-64 half locally:

```
export KOS_ARCH_MATRIX=/tmp/m/x86_64.jsonl KOS_SERIAL_EVIDENCE_DIR=/tmp/m/serial
python3 tools/arch_matrix.py run --arch x86_64 --firmware uefi --level boot --level ring3 -- \
  cmake --build build-x86_64 --target uefi-boot-test
python3 tools/arch_matrix.py report --records /tmp/m/x86_64.jsonl
```

## What the matrix does not claim

- **Physical hardware.** Every result is from QEMU with TCG, on SeaBIOS
  and OVMF. No PC has been tested with the x86-64 kernel, so no physical
  support is claimed.
- **Secure Boot.** The UEFI image is not signed and OVMF runs without
  enrolled keys. The kernel says so ("Secure Boot not verified").
- **ARM** is out of the port (#378).
- **An installer** does not exist. The images are built on the host and
  booted as files.
- **ELF32 programs on the x86-64 kernel** are refused by design.
  [x86_64-apps.md](x86_64-apps.md) lists what runs on x86-64 and what does
  not.
