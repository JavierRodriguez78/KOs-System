#!/usr/bin/env python3
"""lshw with the hardware inventory, in QEMU's text console (#335).

Boots the text shell with test identifiers in SMBIOS types 1, 2 and 3, and
runs lshw:
  - as root: plain lshw keeps the CPU, memory and boot PCI lines and adds a
    line per view; -s VIEW shows a view with its identifiers hidden;
    --serials shows them; --json gives valid JSON for every view, with the
    identifiers only with --serials; unknown sections and -h are clear;
  - as the ordinary account "user": --serials leaves them hidden, says why,
    in text and in JSON.
No identifier may reach the serial log.

usage: hwinfo_lshw_test.py ISO SEED_IMAGE
"""
import json
import os
from pathlib import Path
import re
import sys
import tempfile

sys.dont_write_bytecode = True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import run

SYSTEM_SERIAL = "KOSSYS3350"
UUID = "0C3A9C3E-5D11-4E2A-8F60-3350C0FFEE03"
BOARD_SERIAL = "KOSBRD3351"
CHASSIS_SERIAL = "KOSCHS3352"
SECRETS = (SYSTEM_SERIAL, UUID, UUID.lower(), BOARD_SERIAL, CHASSIS_SERIAL)
VIEWS = ("computer", "board", "firmware", "memory", "disks", "pci")
COLUMNS, ROWS = 80, 25


class Lshw:
    def prepare(self, _disk, work):
        self.vga = work / "cells.bin"
        self.serial = work / "serial.log"

    def qemu_args(self, _work):
        return ["-smbios", f"type=1,manufacturer=KOs Test Labs,product=LSHW-335,serial={SYSTEM_SERIAL},uuid={UUID}",
                "-smbios", f"type=2,manufacturer=KOs Test Labs,product=LSHWB-335,serial={BOARD_SERIAL}",
                "-smbios", f"type=3,manufacturer=KOs Test Labs,serial={CHASSIS_SERIAL}"]

    def exercise(self, shot, qmp, type_text, key):
        account = "root"

        def cells():
            qmp("pmemsave", val=0xB8000, size=COLUMNS * ROWS * 2, filename=str(self.vga))
            raw = self.vga.read_bytes()[::2].decode("ascii", "replace")
            return [raw[i:i + COLUMNS] for i in range(0, len(raw), COLUMNS)]

        def screen():
            return "\n".join(row.rstrip() for row in cells())

        def is_prompt(row):
            row = row.rstrip()
            return row.startswith(account + "@kos:") and row.endswith(("#", "$"))

        def prompt():
            rows = screen().rstrip().splitlines()
            return bool(rows) and is_prompt(rows[-1])

        def enter(line):
            type_text(line)
            key("ret")

        def log():
            return self.serial.read_text(errors="replace")

        def command(line, seconds=60):
            """Runs `line` on a clear screen; returns the rows it printed, unwrapped."""
            enter("clear")
            wait(prompt, "clear prompt")
            enter(line)
            rows = []

            def done():
                nonlocal rows
                rows = cells()
                last = max((i for i, r in enumerate(rows) if r.strip()), default=0)
                return last > 0 and is_prompt(rows[last])
            try:
                wait(done, line, seconds)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
            assert rows[0].startswith(account + "@kos:"), f"{line}: the output scrolled off the screen"
            last = max(i for i, r in enumerate(rows) if r.strip())
            head = re.match(r"\S+@kos:\S*[#$] ", rows[0])
            start = 1 + (head.end() + len(line)) // COLUMNS   # rows the command line took
            out = rows[start:last]
            # The shell reports a non-zero exit status on a row of its own
            code = 0
            if out and (m := re.fullmatch(r"\[Ring 3 program finished with code (\d+)\]", out[-1].strip())):
                code = int(m.group(1))
                out = out[:-1]
            return out, code

        def text(line, code=0):
            out, got = command(line)
            out = "\n".join(r.rstrip() for r in out)
            assert got == code, f"{line}: exit {got}, expected {code}:\n{out}"
            return out

        def document(line, code=0):
            out, got = command(line)
            raw = "".join(out).rstrip()
            assert got == code, f"{line}: exit {got}, expected {code}"
            try:
                return json.loads(raw)
            except json.JSONDecodeError as err:
                raise AssertionError(f"{line}: not JSON ({err}): {raw[:120]!r} ... {raw[max(0, err.pos - 120):err.pos + 120]!r}") from err

        def hidden(out, what):
            leaked = [s for s in SECRETS if s in out]
            assert not leaked, f"{what}: {len(leaked)} identifier(s) shown"

        # ---- root
        out = text("lshw")
        for line in ("CPUs online: ", "PCI boot inventory: ", "1234:1111 class 03/00 display",
                     "Hardware inventory (lshw -s all for every detail, lshw -h for options):",
                     "  Computer: KOs Test Labs LSHW-335", "  Board: KOs Test Labs LSHWB-335",
                     "  BIOS/UEFI: SeaBIOS", "  Memory: ", "  Disks: ", "  PCI: ",
                     "Serial numbers and UUIDs: hidden (root: lshw -s all --serials)"):
            assert line in out, f"plain lshw: no {line!r}:\n{out}"
        hidden(out, "plain lshw")
        print("  plain lshw: CPU, memory and boot PCI kept, a line per view", flush=True)

        out = text("lshw -s computer")
        assert "== Computer ==" in out and "  Product: LSHW-335" in out, out
        assert "  Serial number: hidden (lshw --serials shows it)" in out, out
        assert "  Identifiers: hidden: lshw --serials shows them" in out, out
        assert "CPUs online" not in out, out
        hidden(out, "lshw -s computer")
        out = text("lshw -s computer --serials")
        for s in (SYSTEM_SERIAL, UUID, CHASSIS_SERIAL):
            assert s in out, f"root --serials: identifier missing:\n{out}"
        assert "  Identifiers: shown (asked for with --serials)" in out, out
        out = text("lshw -s board --serials")
        assert BOARD_SERIAL in out, out
        print("  root: identifiers hidden by default, shown with --serials", flush=True)

        for view in VIEWS:
            doc = document(f"lshw --json -s {view}")
            assert doc["format"] == "kos-lshw" and doc["version"] == 1 and doc["caller"] == "administrator", doc
            assert doc["serials_requested"] is False and doc["warning"] is None, doc
            (v,) = doc["views"]
            assert v["key"] == view and v["sections"], v
            for section in v["sections"]:
                assert section["state"] in ("ok", "truncated", "unavailable"), section
                assert section["records"] or section["reason"], section
                for record in section["records"]:
                    assert record["status"] in ("complete", "partial", "not available"), record
                    assert all(isinstance(f["label"], str) and f["label"] for f in record.get("fields", ())), record
            hidden(json.dumps(doc), f"lshw --json -s {view}")
            fields = [f for s in v["sections"] for r in s["records"] for f in r.get("fields", ())]
            print(f"  JSON {view}: {len(fields)} fields", flush=True)
        doc = document("lshw --json -s computer --serials")
        values = {f["value"] for s in doc["views"][0]["sections"] for r in s["records"] for f in r["fields"]}
        assert SYSTEM_SERIAL in values and CHASSIS_SERIAL in values, values
        assert doc["warning"] is None, doc

        out = text("lshw -s memory,bogus", 2)
        assert "lshw: unknown section 'bogus'" in out, out
        out = text("lshw --frobnicate", 2)
        assert "lshw: unknown option '--frobnicate'" in out, out
        out = text("lshw -h")
        assert "Usage: lshw [-s SECTIONS] [--json] [--serials] [-h]" in out and "--serials" in out, out
        out = text("lscpu")
        assert "CPUs online: " in out and "Hardware inventory" not in out, out

        # ---- the ordinary account
        switch_account(enter, screen, "user", "user")
        account = "user"
        wait(prompt, "ordinary user prompt")
        out = text("lshw -s computer --serials", 3)
        hidden(out, "user --serials")
        assert "  Serial number: hidden (administrator only)" in out, out
        assert "  Identifiers: hidden: only root can read them" in out, out
        assert "lshw: serial numbers and UUIDs withheld: only root can read them" in out, out
        doc = document("lshw --json -s computer --serials", 3)
        hidden(json.dumps(doc), "user JSON --serials")
        assert doc["caller"] == "user" and doc["serials_requested"] is True, doc
        assert doc["warning"] == "serial numbers and UUIDs withheld: only root can read them", doc
        out = text("lshw")
        assert "  Computer: KOs Test Labs LSHW-335" in out, out
        hidden(out, "user plain lshw")
        print("  user: identifiers withheld, said so in text and JSON", flush=True)

        leaked = [s for s in SECRETS if s in log()]
        assert not leaked, f"{len(leaked)} test identifier(s) in the serial log"
        print("lshw: views, JSON, root-only serial numbers, clear errors: PASS", flush=True)


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    iso, seed = (Path(p).resolve(strict=True) for p in sys.argv[1:3])
    os.environ.setdefault("KOS_QEMU_CPUS", "2")
    with tempfile.TemporaryDirectory(prefix="kos-lshw-") as raw:
        run(iso, seed, False, Path(raw), scenario=Lshw())
    print("lshw in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
