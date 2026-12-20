#!/usr/bin/env python3
"""Check that the matrix never counts fallback as a KVM test."""
from contextlib import redirect_stderr, redirect_stdout
import errno
import io
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import qemu_accel


class QemuAccelerationTest(unittest.TestCase):
    def test_strict_name(self):
        for name in ("tcg", "kvm"):
            with patch.dict("os.environ", {"KOS_QEMU_ACCEL": name}):
                self.assertEqual(qemu_accel.selected(), name)
        with patch.dict("os.environ", {"KOS_QEMU_ACCEL": "kvm:tcg"}):
            with self.assertRaises(ValueError):
                qemu_accel.selected()

    def test_permission_denied_never_starts_qemu(self):
        with patch("qemu_accel.os.open", side_effect=PermissionError(errno.EACCES, "Permission denied")), \
             patch("qemu_accel.subprocess.run") as qemu, redirect_stderr(io.StringIO()):
            self.assertEqual(qemu_accel.preflight("kvm"), 77)
            qemu.assert_not_called()

    def test_qmp_must_confirm_kvm(self):
        for enabled, expected in (("false", 1), ("true", 0)):
            out = '{"return":{"enabled":' + enabled + '},"id":"query-kvm"}\n'
            reply = subprocess.CompletedProcess(args=[], returncode=0, stdout=out, stderr="")
            with patch("qemu_accel.os.open", return_value=8), patch("qemu_accel.os.close"), \
                 patch("qemu_accel.subprocess.run", return_value=reply) as qemu, \
                 redirect_stderr(io.StringIO()), redirect_stdout(io.StringIO()):
                self.assertEqual(qemu_accel.preflight("kvm"), expected)
                args = qemu.call_args.args[0]
                self.assertEqual(args[args.index("-accel") + 1], "kvm")
                self.assertNotIn("tcg", args)
                self.assertIn("-S", args)


if __name__ == "__main__":
    unittest.main()
