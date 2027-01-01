#!/usr/bin/env python3
"""The architecture matrix of the CI (#390): what compiles, boots and runs
Ring 3 code, per architecture, firmware and vCPU count, in QEMU.

The QEMU tests record cells as they go; this tool turns them into one table.

  rows     i386 BIOS 1/4 vCPU, x86-64 BIOS (test ISO) 1/4 vCPU,
           x86-64 UEFI (OVMF) 1/4 vCPU, plus any other row a test records
  levels   compile   the kernel, programs and image for that firmware built
           boot      the kernel reached its ready line on that firmware
           ring3     Ring 3 processes ran their checks
           desktop   drivers, desktop, keys and mouse (x86-64: OVMF only)
           apps      the reference programs: shell, files, a window

Library (the QEMU tests call these; both do nothing without their variable):

  record(arch, firmware, cpus, level, ok, detail)   -> $KOS_ARCH_MATRIX (JSON lines)
  keep_serial(log, name)                            -> $KOS_SERIAL_EVIDENCE_DIR/<name>.log
                                                       (also records the firmware line seen)

Commands:

  arch_matrix.py run --arch A --firmware F --level L [--level L2] [--cpus N] -- COMMAND...
        runs COMMAND and records its exit status for each level (cpus '*':
        every row of A/F); a test's own records add rows and details
  arch_matrix.py host --output host.json
        QEMU, firmware and GRUB versions on this runner, OVMF's sha256
  arch_matrix.py report --records FILE... [--host host.json] [--i386-receipts DIR]
                        [--require ARCH ...] [--json out.json]
        the table (Markdown on stdout); exit 1 if a required cell failed or
        did not run. i386 cells come from the Ring 3 shard receipts: a shard
        boots KOs and runs its Ring 3 programs, so boot, ring3 and apps share
        that evidence.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

LEVELS = ("compile", "boot", "ring3", "desktop", "apps")
TITLES = {"compile": "compiles", "boot": "boots", "ring3": "Ring 3", "desktop": "drivers + desktop",
          "apps": "shell, files, window"}
ARCHS = ("i386", "x86_64")
FIRMWARES = ("bios", "uefi")
ROWS = (("i386", "bios", 1), ("i386", "bios", 4), ("x86_64", "bios", 1), ("x86_64", "bios", 4),
        ("x86_64", "uefi", 1), ("x86_64", "uefi", 4))
# Cells no CI test can fill, and why
NOT_APPLICABLE = {
    ("x86_64", "bios", "desktop"): "input tested under OVMF",
    ("x86_64", "bios", "apps"): "the test ISO has no data partition",
}
FIRMWARE_LINE = re.compile(r"KOS64: firmware: ([^\r\n]{1,300})")
SERIAL_LIMIT = 1024 * 1024
NAME = re.compile(r"[A-Za-z0-9_.-]{1,100}")


def _append(entry: dict) -> None:
    target = os.environ.get("KOS_ARCH_MATRIX")
    if not target:
        return
    Path(target).parent.mkdir(parents=True, exist_ok=True)
    with open(target, "a", encoding="utf-8") as f:
        f.write(json.dumps(entry, sort_keys=True) + "\n")


def record(arch: str, firmware: str, cpus, level: str, ok: bool, detail: str = "") -> None:
    if arch not in ARCHS or firmware not in FIRMWARES or level not in LEVELS:
        raise ValueError(f"unknown cell {arch}/{firmware}/{level}")
    if cpus != "*" and not (isinstance(cpus, int) and 1 <= cpus <= 64):
        raise ValueError(f"bad vCPU count {cpus!r}")
    _append({"kind": "cell", "arch": arch, "firmware": firmware, "cpus": cpus, "level": level,
             "result": "pass" if ok else "fail", "detail": str(detail)[:200]})


def keep_serial(log: Path, name: str) -> None:
    """A copy of a serial log (its last MiB) as CI evidence; the firmware line it shows"""
    if not NAME.fullmatch(name):
        raise ValueError(f"bad evidence name {name!r}")
    try:
        data = Path(log).read_bytes()
    except OSError:
        return
    m = FIRMWARE_LINE.search(data.decode(errors="replace"))
    if m:
        _append({"kind": "firmware", "line": m.group(1).strip(), "log": name})
    target = os.environ.get("KOS_SERIAL_EVIDENCE_DIR")
    if not target:
        return
    folder = Path(target)
    folder.mkdir(parents=True, exist_ok=True)
    (folder / f"{name}.log").write_bytes(data[-SERIAL_LIMIT:])


def _version(command) -> str:
    try:
        out = subprocess.run(command, capture_output=True, text=True, timeout=20)
    except (OSError, subprocess.SubprocessError):
        return "not installed"
    text = (out.stdout or out.stderr).strip().splitlines()
    return text[0][:120] if out.returncode == 0 and text else "not installed"


def host_info() -> dict:
    info = {"qemu": _version(["qemu-system-x86_64", "--version"]),
            "packages": {p: _version(["dpkg-query", "-W", "-f", "${Version}", p])
                         for p in ("qemu-system-x86", "ovmf", "seabios", "grub-pc-bin", "grub-efi-amd64-bin")}}
    for code in ("/usr/share/OVMF/OVMF_CODE_4M.fd", "/usr/share/OVMF/OVMF_CODE.fd"):
        if Path(code).is_file():
            info["ovmf_code"] = {"path": code, "sha256": hashlib.sha256(Path(code).read_bytes()).hexdigest()}
            break
    return info


def load(paths) -> list:
    entries = []
    for path in paths:
        p = Path(path)
        if not p.is_file():
            continue
        for n, line in enumerate(p.read_text(encoding="utf-8").splitlines(), 1):
            if not line.strip():
                continue
            e = json.loads(line)
            if not isinstance(e, dict) or e.get("kind") not in ("cell", "firmware"):
                raise ValueError(f"{p}:{n}: not a matrix entry")
            if e["kind"] == "cell" and (e.get("arch") not in ARCHS or e.get("firmware") not in FIRMWARES or
                                        e.get("level") not in LEVELS or e.get("result") not in ("pass", "fail")):
                raise ValueError(f"{p}:{n}: bad cell")
            entries.append(e)
    return entries


def i386_cells(directory, ident=None, reuse=None) -> list:
    """i386 rows from the Ring 3 shard receipts of this run"""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import ci_ring3_shards as shards   # noqa: E402  (needs the run's identity variables)
    if reuse is None:
        reuse = os.environ.get("KOS_CI_REUSE_IMAGES", "1") != "0"
    if ident is None:
        ident = shards.identity()
    cells = []
    for cpus in shards.CPUS:
        try:
            rows = shards.verify_receipts(Path(directory), cpus, reuse, ident, combined=True)
        except (OSError, ValueError) as error:
            for level in ("compile", "boot", "ring3", "apps"):
                cells.append({"kind": "cell", "arch": "i386", "firmware": "bios", "cpus": cpus, "level": level,
                              "result": "fail", "detail": str(error)[:200]})
            continue
        targets = sum(1 for s in shards.SHARDS for _ in shards.targets(cpus, s))
        detail = f"{targets} QEMU targets in {len(rows)} shards"
        for level, text in (("compile", "image profiles built and verified"), ("boot", detail),
                            ("ring3", detail), ("apps", "the /bin programs of " + detail)):
            cells.append({"kind": "cell", "arch": "i386", "firmware": "bios", "cpus": cpus, "level": level,
                          "result": "pass", "detail": text})
    return cells


def table(entries, required_archs=()) -> tuple:
    """(markdown, rows as data, problems) for these entries"""
    cells = [e for e in entries if e["kind"] == "cell"]
    rows = list(ROWS)
    for e in cells:
        key = (e["arch"], e["firmware"], e["cpus"])
        if e["cpus"] != "*" and key not in rows:
            rows.append(key)
    rows.sort(key=lambda r: (ARCHS.index(r[0]), FIRMWARES.index(r[1]), r[2]))
    data, problems = [], []
    for arch, firmware, cpus in rows:
        row = {"arch": arch, "firmware": firmware, "cpus": cpus, "levels": {}}
        for level in LEVELS:
            # A whole-test record ('*') covers the rows every test runs (1
            # and 4 vCPU) and compile everywhere; an extra row (2 vCPU) shows
            # only what a test recorded for it. A failure covers all.
            mine = [e for e in cells if e["arch"] == arch and e["firmware"] == firmware and e["level"] == level
                    and (e["cpus"] == cpus or e["cpus"] == "*" and (
                        level == "compile" or e["result"] == "fail" or (arch, firmware, cpus) in ROWS))]
            if any(e["result"] == "fail" for e in mine):
                state = "fail"
                detail = next(e["detail"] for e in mine if e["result"] == "fail")
            elif mine:
                state = "pass"
                detail = "; ".join(dict.fromkeys(e["detail"] for e in mine if e["detail"]))
            elif (arch, firmware, level) in NOT_APPLICABLE or arch == "i386" and level == "desktop":
                state = "n/a"
                detail = NOT_APPLICABLE.get((arch, firmware, level), "in the i386 desktop suites")
            else:
                state = "not run"
                detail = ""
            row["levels"][level] = {"state": state, "detail": detail}
            if arch in required_archs and (arch, firmware, cpus) in ROWS and state in ("fail", "not run"):
                problems.append(f"{arch} {firmware} {cpus} vCPU: {TITLES[level]}: {state}"
                                + (f" ({detail})" if detail else ""))
        data.append(row)
    mark = {"pass": "PASS", "fail": "**FAIL**", "n/a": "n/a", "not run": "not run"}
    lines = ["| Architecture | Firmware | vCPU | " + " | ".join(TITLES[l] for l in LEVELS) + " |",
             "|---|---|---:|" + "---|" * len(LEVELS)]
    for row in data:
        fw = {"bios": "BIOS (SeaBIOS)", "uefi": "UEFI (OVMF)"}[row["firmware"]]
        if row["arch"] == "x86_64" and row["firmware"] == "bios":
            fw = "BIOS (SeaBIOS), test ISO"
        lines.append(f"| {row['arch']} | {fw} | {row['cpus']} | "
                     + " | ".join(mark[row["levels"][l]["state"]] for l in LEVELS) + " |")
    return "\n".join(lines), data, problems


def report(entries, host=None, required_archs=()) -> tuple:
    text, data, problems = table(entries, required_archs)
    out = ["## Architecture matrix (QEMU)", "", text, ""]
    details = [(r, l, r["levels"][l]) for r in data for l in LEVELS if r["levels"][l]["detail"]]
    if details:
        out += ["<details><summary>What each cell ran</summary>", ""]
        out += [f"- {r['arch']} {r['firmware']} {r['cpus']} vCPU, {TITLES[l]}: {c['state']}: {c['detail']}"
                for r, l, c in details]
        out += ["", "</details>", ""]
    seen = list(dict.fromkeys(e["line"] for e in entries if e["kind"] == "firmware"))
    if seen or host:
        out += ["### Firmware", ""]
        out += [f"- seen by the kernel: `{line}`" for line in seen]
        if host:
            out.append(f"- runner: {host.get('qemu', '?')}")
            out += [f"- package {p}: {v}" for p, v in sorted(host.get("packages", {}).items())]
            if "ovmf_code" in host:
                out.append(f"- {host['ovmf_code']['path']}: sha256 {host['ovmf_code']['sha256']}")
        out.append("")
    out.append("Results are from QEMU only. Physical hardware, Secure Boot, ARM and an installer are not "
               "tested here (kernel/docs/arch-matrix.md).")
    if problems:
        out += ["", "**Required cells not passing:**", ""] + [f"- {p}" for p in problems]
    return "\n".join(out) + "\n", data, problems


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="action", required=True)
    run = sub.add_parser("run")
    run.add_argument("--arch", choices=ARCHS, required=True)
    run.add_argument("--firmware", choices=FIRMWARES, required=True)
    run.add_argument("--level", choices=LEVELS, required=True, action="append")
    run.add_argument("--cpus", default="*")
    run.add_argument("--detail", default="")
    run.add_argument("command", nargs=argparse.REMAINDER)
    host = sub.add_parser("host")
    host.add_argument("--output", type=Path, required=True)
    rep = sub.add_parser("report")
    rep.add_argument("--records", nargs="*", default=[])
    rep.add_argument("--host", type=Path)
    rep.add_argument("--i386-receipts", type=Path)
    rep.add_argument("--require", nargs="*", default=[], choices=ARCHS)
    rep.add_argument("--json", type=Path)
    args = ap.parse_args()

    if args.action == "run":
        command = args.command[1:] if args.command[:1] == ["--"] else args.command
        if not command:
            ap.error("run: no command")
        cpus = args.cpus if args.cpus == "*" else int(args.cpus)
        try:
            rc = subprocess.call(command)
        except OSError:
            rc = 127
        for level in args.level:
            record(args.arch, args.firmware, cpus, level, rc == 0,
                   args.detail if rc == 0 else f"{Path(command[-1]).name}: exit status {rc}")
        return rc
    if args.action == "host":
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(json.dumps(host_info(), indent=1, sort_keys=True) + "\n")
        return 0
    entries = load(args.records)
    if args.i386_receipts:
        entries += i386_cells(args.i386_receipts)
    info = json.loads(args.host.read_text()) if args.host and args.host.is_file() else None
    text, data, problems = report(entries, info, tuple(args.require))
    sys.stdout.write(text)
    if args.json:
        args.json.write_text(json.dumps({"rows": data, "problems": problems, "host": info}, indent=1) + "\n")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
