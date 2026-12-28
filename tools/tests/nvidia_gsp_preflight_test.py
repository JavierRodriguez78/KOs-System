#!/usr/bin/env python3
"""Synthetic tests: no NVIDIA firmware or hardware is needed."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import nvidia_gsp_preflight as check


class Preflight(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.data = b"fixture" * 10000
        self.item = check.Artifact("nvidia/tu116/test.bin", len(self.data),
                                   hashlib.sha256(self.data).hexdigest())
        self.path = self.root / self.item.path
        self.path.parent.mkdir(parents=True)
        self.path.write_bytes(self.data)

    def verify(self, status):
        result = check.report(self.root, (self.item,))
        self.assertEqual(result["files"][0]["status"], status)
        self.assertEqual(result["catalog_matches"], status == "match")
        self.assertFalse(result["signature_verified"])
        self.assertFalse(result["complete_boot_bundle"])
        self.assertFalse(result["boot_authorized"])

    def test_exact_multichunk_digest(self):
        self.verify("match")

    def test_equal_size_corruption(self):
        self.path.write_bytes(b"x" + self.data[1:])
        self.verify("digest_mismatch")

    def test_truncated(self):
        self.path.write_bytes(self.data[:-1])
        self.verify("size_mismatch")

    def test_appended(self):
        self.path.write_bytes(self.data + b"x")
        self.verify("size_mismatch")

    def test_missing(self):
        self.path.unlink()
        self.verify("missing")

    def test_symlink_file(self):
        self.path.rename(self.root / "actual.bin")
        self.path.symlink_to(self.root / "actual.bin")
        self.verify("not_regular")

    def test_symlink_parent(self):
        self.path.parent.rename(self.root / "actual")
        self.path.parent.symlink_to(self.root / "actual", target_is_directory=True)
        self.verify("unreadable_or_unsafe")

    def test_nonregular(self):
        self.path.unlink()
        os.mkfifo(self.path)
        self.verify("not_regular")

    def test_wrong_root(self):
        result = check.report(self.root / "absent", (self.item,))
        self.assertEqual(result["files"][0]["status"], "invalid_root")
        self.assertFalse(result["catalog_matches"])

    def test_catalog_pinning(self):
        self.assertEqual(check.VERSION, "570.144")
        self.assertEqual(len(check.ARTIFACTS), 6)
        self.assertEqual(len({entry.path for entry in check.ARTIFACTS}), 6)
        self.assertTrue(all(entry.size > 0 and len(bytes.fromhex(entry.sha256)) == 32
                            for entry in check.ARTIFACTS))
        self.assertEqual(check.ARTIFACTS[0].size, 28542040)

    def test_real_cli_empty_catalog_is_denied(self):
        run = subprocess.run([sys.executable, "-B", str(TOOLS / "nvidia_gsp_preflight.py"),
                              str(self.root)], capture_output=True, text=True, check=False)
        self.assertEqual(run.returncode, 1)
        result = json.loads(run.stdout)
        self.assertEqual(len(result["files"]), 6)
        self.assertFalse(result["catalog_matches"])
        self.assertFalse(result["boot_authorized"])


if __name__ == "__main__":
    unittest.main()
