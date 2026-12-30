#!/usr/bin/env python3
"""The hardware inventory's validation matrix (#336).

Runs every hardware inventory check of tracker #327 and writes one report:

  host   the host tests in kernel/tests/hwinfo (each test_*.cpp, built with
         ASan/UBSan), the coherence matrix among them;
  qemu   the QEMU scenarios: SMBIOS tables, firmware, PCI, disks, the Ring 3
         record, lshw and System Info's Hardware tab;
  open   what this matrix cannot validate here (a UEFI boot, a real PC),
         listed with the reason, never counted as passed.

The report (Markdown and JSON) holds the outcome, the time and the last lines
of each row; the full output of a row is kept next to it. The QEMU tests use
test identifiers only and fail when one reaches a serial log, so the report
carries no real serial number.

usage: hwinfo_matrix.py [--build DIR] [--report DIR] [--host-only] [--only ID[,ID...]]
exit: 0 when every row that ran passed, 1 otherwise, 2 on bad usage.
"""
import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parent.parent
TESTS = ROOT / "kernel" / "tests" / "hwinfo"
FLAGS = ["-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
         "-fsanitize=address,undefined", "-fno-sanitize-recover=all", "-I", str(ROOT / "kernel" / "include")]

# id, what it covers, the script and whether it needs the seed image, time limit (s)
QEMU = [
    ("qemu-smbios", "SMBIOS 2.x/3.x entry points, table at the top of RAM, types 1/2/3/17 incl. empty and "
                    "soldered slots, type 0 firmware with and without strings, hypervisor evidence; 1 and 4 vCPU",
     "hwinfo_smbios_test.py", False, 1800),
    ("qemu-pci", "display, network and audio functions with, without and with scaffold drivers; 1 and 4 vCPU",
     "hwinfo_pci_test.py", False, 900),
    ("qemu-disks", "two identified disks, MBR past the end of the disk, AHCI/virtio/NVMe not read, "
                   "blank disk, no disk; the test disk unchanged",
     "hwinfo_disk_test.py", True, 900),
    ("qemu-record", "the Ring 3 record: root with and without the request, the ordinary account denied, ABI checks",
     "hwinfo_inventory_test.py", True, 900),
    ("qemu-lshw", "lshw in the text console: overview, -s, --serials, --json, the ordinary account",
     "hwinfo_lshw_test.py", True, 900),
    ("qemu-gui", "the Hardware tab: every view, hidden IDs, copy/paste, reveal/hide, lshw in the desktop terminal",
     "hwinfo_tab_test.py", True, 1200),
]

OPEN = [
    ("uefi-boot", "SMBIOS from the EFI configuration table, boot mode UEFI, Secure Boot state",
     "not run: the ISO has the BIOS GRUB only (#382); host-tested with synthetic EFI32/EFI64 tables "
     "and the UEFI desktop machine of the coherence matrix"),
    ("real-pc", "a physical machine: vendor tables, real disks and devices, no hypervisor",
     "not run: needs a test PC; follow kernel/docs/hwinfo-validation.md (no --serials in published output)"),
]


def tail(text: str, lines: int = 6) -> str:
    return "\n".join(text.strip().splitlines()[-lines:])


def run(cmd, log: Path, limit: int):
    start = time.monotonic()
    try:
        p = subprocess.run(cmd, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, errors="replace", timeout=limit)
        out, code = p.stdout, p.returncode
    except subprocess.TimeoutExpired as e:
        out = (e.stdout or b"").decode(errors="replace") if isinstance(e.stdout, bytes) else (e.stdout or "")
        out += f"\n[time limit of {limit} s reached]"
        code = -1
    log.write_text(out)
    return code, out, time.monotonic() - start


def host_rows(report: Path):
    rows = []
    bins = report / "bin"
    bins.mkdir(exist_ok=True)
    for src in sorted(TESTS.glob("test_*.cpp")):
        name = src.stem[len("test_"):]
        exe = bins / name
        log = report / f"host-{name}.log"
        code, out, secs = run(["g++", *FLAGS, str(src), "-o", str(exe)], log, 300)
        if code == 0:
            code, out, secs2 = run([str(exe)], log, 300)
            secs += secs2
        rows.append({"id": f"host-{name}", "kind": "host", "covers": f"kernel/tests/hwinfo/{src.name}",
                     "outcome": "pass" if code == 0 else "fail", "seconds": round(secs, 1),
                     "log": log.name, "tail": tail(out, 3)})
        print(f"  {rows[-1]['id']:<28} {rows[-1]['outcome']}", flush=True)
    return rows


def qemu_rows(report: Path, build: Path, only):
    iso, seed = build / "mykernel.iso", build / "images" / "kos-seed.img"
    rows = []
    for ident, covers, script, needs_seed, limit in QEMU:
        if only and ident not in only:
            continue
        row = {"id": ident, "kind": "qemu", "covers": covers, "log": f"{ident}.log"}
        missing = [p for p in ([iso, seed] if needs_seed else [iso]) if not p.exists()]
        if missing:
            row.update(outcome="fail", seconds=0, tail="missing " + ", ".join(map(str, missing)) +
                       " (cmake --build BUILD --target iso diskimg)")
        else:
            cmd = [sys.executable, "-B", str(ROOT / "tools" / script), str(iso)]
            if needs_seed:
                cmd.append(str(seed))
            code, out, secs = run(cmd, report / row["log"], limit)
            row.update(outcome="pass" if code == 0 else "fail", seconds=round(secs, 1), tail=tail(out))
        rows.append(row)
        print(f"  {ident:<28} {row['outcome']} ({row['seconds']} s)", flush=True)
    return rows


def write_report(report: Path, rows):
    (report / "matrix.json").write_text(json.dumps({"tracker": 327, "issue": 336, "rows": rows}, indent=2) + "\n")
    lines = ["# Hardware inventory validation matrix", "",
             "| Row | Kind | Outcome | Time | Covers |", "|---|---|---|---|---|"]
    for r in rows:
        t = f"{r['seconds']} s" if r.get("seconds") is not None else ""
        lines.append(f"| {r['id']} | {r['kind']} | {r['outcome']} | {t} | {r['covers']} |")
    lines.append("")
    for r in rows:
        if r["outcome"] == "fail":
            lines += [f"## {r['id']}: fail", "", "```", r["tail"], "```", ""]
    (report / "matrix.md").write_text("\n".join(lines))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--build", default=str(ROOT / "build"), help="CMake build directory (ISO and seed image)")
    ap.add_argument("--report", default=None, help="report directory (default BUILD/hwinfo-matrix)")
    ap.add_argument("--host-only", action="store_true", help="only the host tests")
    ap.add_argument("--only", default="", help="QEMU rows to run, comma separated (default: all)")
    a = ap.parse_args()
    build = Path(a.build).resolve()
    report = Path(a.report).resolve() if a.report else build / "hwinfo-matrix"
    report.mkdir(parents=True, exist_ok=True)
    only = {x for x in a.only.split(",") if x}
    unknown = only - {q[0] for q in QEMU}
    if unknown:
        print(f"unknown QEMU rows: {', '.join(sorted(unknown))}", file=sys.stderr)
        return 2

    print("host tests:", flush=True)
    rows = host_rows(report)
    if not a.host_only:
        print("QEMU:", flush=True)
        rows += qemu_rows(report, build, only)
    for ident, covers, why in OPEN:
        rows.append({"id": ident, "kind": "open", "covers": covers, "outcome": why, "seconds": None})
    write_report(report, rows)
    failed = [r["id"] for r in rows if r["outcome"] == "fail"]
    ran = [r for r in rows if r["kind"] != "open"]
    print(f"hardware inventory matrix: {len(ran) - len(failed)}/{len(ran)} rows passed, "
          f"{len(OPEN)} not validated here; report {report / 'matrix.md'}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
