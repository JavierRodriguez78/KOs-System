#!/usr/bin/env python3
"""Exercise accelerator preflight without a guest or access to KVM."""
import contextlib
import errno
import io
import json
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import qemu_accel


def reply(enabled):
    return json.dumps({"id": "query-kvm", "return": {"enabled": enabled}})


class QemuAccelPreflightTest(unittest.TestCase):
    def run_preflight(self, mode, result):
        with patch.object(qemu_accel.os, "open", return_value=42) as open_device, \
                patch.object(qemu_accel.os, "close") as close_device, \
                patch.object(qemu_accel.subprocess, "run", return_value=result) as run, \
                contextlib.redirect_stderr(io.StringIO()), contextlib.redirect_stdout(io.StringIO()):
            status = qemu_accel.preflight(mode)
        params = run.call_args.args[0]
        self.assertEqual(params[params.index("-accel") + 1], mode)
        self.assertEqual(params[params.index("-nic") + 1], "none")
        self.assertIn("-S", params)
        self.assertIn("-nodefaults", params)
        commands = [json.loads(line)["execute"] for line in run.call_args.kwargs["input"].splitlines()]
        self.assertEqual(commands, ["qmp_capabilities", "query-kvm", "quit"])
        run.assert_called_once()
        if mode == "kvm":
            self.assertEqual(open_device.call_args.args[0], "/dev/kvm")
            close_device.assert_called_once_with(42)
        else:
            open_device.assert_not_called()
        return status

    def test_device_unavailable_never_launches_qemu(self):
        for error in (errno.ENOENT, errno.EACCES, errno.EPERM, errno.ENODEV):
            with self.subTest(error=error), \
                    patch.object(qemu_accel.os, "open", side_effect=OSError(error, "unavailable")), \
                    patch.object(qemu_accel.subprocess, "run") as run, \
                    contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(qemu_accel.preflight("kvm"), 77)
                run.assert_not_called()

    def test_each_accelerator_must_be_confirmed(self):
        for mode, enabled in (("tcg", False), ("kvm", True)):
            with self.subTest(mode=mode):
                self.assertEqual(self.run_preflight(mode, subprocess.CompletedProcess(
                    [], 0, reply(enabled), "")), 0)

    def test_mismatch_and_malformed_qmp_do_not_pass(self):
        for output in (reply(False), "broken", "[]", "{}", reply(1)):
            with self.subTest(output=output):
                self.assertEqual(self.run_preflight("kvm", subprocess.CompletedProcess(
                    [], 0, output, "")), 1)

    def test_initialization_failure_does_not_fall_back(self):
        self.assertEqual(self.run_preflight("kvm", subprocess.CompletedProcess(
            [], 1, "", "Cannot initialize KVM")), 1)


if __name__ == "__main__":
    unittest.main()
