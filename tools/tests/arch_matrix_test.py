#!/usr/bin/env python3
"""tools/arch_matrix.py (#390): records, serial evidence, the table, i386 receipts."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import arch_matrix as m  # noqa: E402
import ci_ring3_shards as shards  # noqa: E402

IDENT = {"revision": "a" * 40, "run_id": "46301", "attempt": 1}
UEFI_LINE = ('KOS64: firmware: UEFI vendor "EDK II" revision 0x10000; SMBIOS 3.0 from the EFI configuration '
             'table: BIOS "EDK II" version "2024.02" date 2024-02-01')


class Matrix(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="arch-matrix-"))
        self.records = self.dir / "x.jsonl"
        self.env = mock.patch.dict(os.environ, {"KOS_ARCH_MATRIX": str(self.records),
                                                "KOS_SERIAL_EVIDENCE_DIR": str(self.dir / "serial")})
        self.env.start()

    def tearDown(self):
        self.env.stop()

    def full_x64(self):
        for fw in ("bios", "uefi"):
            m.record("x86_64", fw, "*", "compile", True, "built")
            for cpus in (1, 4):
                m.record("x86_64", fw, cpus, "boot", True)
                m.record("x86_64", fw, cpus, "ring3", True, "init")
        for cpus in (1, 4):
            m.record("x86_64", "uefi", cpus, "desktop", True)
            m.record("x86_64", "uefi", cpus, "apps", True)

    def test_records_need_a_variable_and_known_cells(self):
        with mock.patch.dict(os.environ, {"KOS_ARCH_MATRIX": ""}):
            m.record("x86_64", "bios", 1, "boot", True)
        self.assertFalse(self.records.exists())
        for bad in (("arm", "bios", 1, "boot"), ("x86_64", "coreboot", 1, "boot"),
                    ("x86_64", "bios", 1, "login"), ("x86_64", "bios", 0, "boot"), ("x86_64", "bios", "4", "boot")):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                m.record(*bad, True)
        m.record("x86_64", "bios", 1, "boot", False, "x" * 500)
        e = json.loads(self.records.read_text())
        self.assertEqual((e["result"], len(e["detail"])), ("fail", 200))

    def test_serial_kept_and_firmware_line_recorded(self):
        log = self.dir / "serial.log"
        log.write_bytes(b"x" * (2 * m.SERIAL_LIMIT) + ("\r\n" + UEFI_LINE + "\r\n").encode())
        m.keep_serial(log, "x86_64-uefi-01")
        kept = (self.dir / "serial" / "x86_64-uefi-01.log").read_bytes()
        self.assertEqual(len(kept), m.SERIAL_LIMIT)
        self.assertTrue(kept.endswith(UEFI_LINE.encode() + b"\r\n"))
        e = m.load([self.records])
        self.assertEqual(e[0]["line"], UEFI_LINE.split("firmware: ", 1)[1])
        m.keep_serial(self.dir / "missing.log", "gone")          # a boot that wrote nothing: no error
        with self.assertRaises(ValueError):
            m.keep_serial(log, "../escape")

    def test_table_states_and_required_cells(self):
        self.full_x64()
        text, rows, problems = m.report(m.load([self.records]), None, ("x86_64",))
        self.assertEqual(problems, [])
        bios1 = next(r for r in rows if r["arch"] == "x86_64" and r["firmware"] == "bios" and r["cpus"] == 1)
        self.assertEqual(bios1["levels"]["compile"]["state"], "pass")
        self.assertEqual(bios1["levels"]["apps"]["state"], "n/a")
        self.assertIn("| x86_64 | UEFI (OVMF) | 4 | PASS | PASS | PASS | PASS | PASS |", text)
        self.assertIn("| i386 | BIOS (SeaBIOS) | 1 | not run | not run | not run | n/a | not run |", text)
        self.assertIn("Physical hardware, Secure Boot, ARM and an installer are not tested here", text)
        # i386 required without receipts: every applicable cell is a problem
        _, _, problems = m.report(m.load([self.records]), None, ("i386", "x86_64"))
        self.assertEqual(len(problems), 8)
        # one failure wins over passes; an extra row appears; a missing cell is reported
        m.record("x86_64", "uefi", 4, "apps", False, "apps-test: exit status 1")
        m.record("x86_64", "bios", 2, "boot", True, "2 GiB")
        self.records.write_text("\n".join(l for l in self.records.read_text().splitlines()
                                          if '"desktop"' not in l or '"cpus": 1' not in l) + "\n")
        text, rows, problems = m.report(m.load([self.records]), None, ("x86_64",))
        self.assertIn("| x86_64 | UEFI (OVMF) | 4 | PASS | PASS | PASS | PASS | **FAIL** |", text)
        self.assertIn("| x86_64 | BIOS (SeaBIOS), test ISO | 2 | PASS | PASS | not run | n/a | n/a |", text)
        # a whole-test pass does not claim a row the test did not run
        m.record("x86_64", "uefi", "*", "desktop", True, "desktop-test")
        m.record("x86_64", "uefi", 2, "boot", True, "pc, 2 GiB")
        _, rows2, _ = m.report(m.load([self.records]), None, ())
        uefi2 = next(r for r in rows2 if r["firmware"] == "uefi" and r["cpus"] == 2)
        self.assertEqual((uefi2["levels"]["compile"]["state"], uefi2["levels"]["boot"]["state"],
                          uefi2["levels"]["desktop"]["state"]), ("pass", "pass", "not run"))
        self.assertEqual(sorted(problems), [
            "x86_64 uefi 1 vCPU: drivers + desktop: not run",
            "x86_64 uefi 4 vCPU: shell, files, window: fail (apps-test: exit status 1)"])

    def test_bad_records_refused(self):
        for line in ('{"kind":"cell","arch":"x86_64","firmware":"uefi","cpus":1,"level":"boot","result":"ok"}',
                     '{"kind":"other"}', '[1]'):
            self.records.write_text(line + "\n")
            with self.subTest(line=line), self.assertRaises(ValueError):
                m.load([self.records])

    def test_run_records_exit_status(self):
        cmd = [sys.executable, "-B", str(TOOLS / "arch_matrix.py"), "run", "--arch", "x86_64", "--firmware", "uefi",
               "--level", "boot", "--level", "ring3", "--"]
        self.assertEqual(subprocess.call(cmd + [sys.executable, "-c", "pass"]), 0)
        self.assertEqual(subprocess.call(cmd + [sys.executable, "-c", "raise SystemExit(3)"]), 3)
        e = m.load([self.records])
        self.assertEqual([(x["level"], x["result"], x["cpus"]) for x in e],
                         [("boot", "pass", "*"), ("ring3", "pass", "*"), ("boot", "fail", "*"), ("ring3", "fail", "*")])
        self.assertIn("exit status 3", e[-1]["detail"])

    def receipts(self, root: Path, reuse=True, skip=None):
        for cpus in shards.CPUS:
            for shard in shards.SHARDS:
                if (cpus, shard) == skip:
                    continue
                folder = root / f"kos-ring3-result-{cpus}-{shard}"
                folder.mkdir(parents=True)
                (folder / "receipt.json").write_text(json.dumps({
                    "schema": 1, **IDENT, "cpus": cpus, "shard": shard, "reuse": reuse, "result": "pass",
                    "steps": shards.required(cpus, shard, reuse), "elapsed_ms": 1000}))

    def test_i386_rows_from_receipts(self):
        good = self.dir / "good"
        self.receipts(good)
        cells = m.i386_cells(good, IDENT, True)
        self.full_x64()
        _, rows, problems = m.report(m.load([self.records]) + cells, None, ("i386", "x86_64"))
        self.assertEqual(problems, [])
        i386 = [r for r in rows if r["arch"] == "i386"]
        self.assertEqual([r["cpus"] for r in i386], [1, 4])
        self.assertTrue(all(r["levels"][l]["state"] == "pass" for r in i386 for l in ("compile", "boot", "ring3", "apps")))
        self.assertIn("QEMU targets in 5 shards", i386[0]["levels"]["boot"]["detail"])
        # a missing shard fails both rows (the receipt set is verified as a whole)
        bad = self.dir / "bad"
        self.receipts(bad, skip=(4, "ide"))
        cells = m.i386_cells(bad, IDENT, True)
        self.assertTrue(cells and all(c["result"] == "fail" for c in cells))


if __name__ == "__main__":
    unittest.main()
