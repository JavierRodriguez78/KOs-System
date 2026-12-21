"""A worker error must not hide an assertion in the VM scenario."""
import os
from pathlib import Path
import socket
import struct
import sys
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ring3_trace_fixture as fixture


class CleanupTest(unittest.TestCase):
    def exercise(self, primary):
        entered = threading.Event()

        def fail_response(*_args):
            entered.set()
            raise ValueError("fixture sentinel")

        with patch.object(fixture, "response", side_effect=fail_response):
            with fixture.trace_fixture() as (fd, _):
                with socket.socket(fileno=os.dup(fd)) as peer:
                    peer.sendall(struct.pack("!I", 14) + bytes(14))
                    self.assertTrue(entered.wait(2))
                if primary:
                    raise primary

    def test_primary_scenario_error_survives(self):
        primary = RuntimeError("scenario sentinel")
        with self.assertRaisesRegex(RuntimeError, "^scenario sentinel$") as caught:
            self.exercise(primary)
        self.assertIs(caught.exception, primary)
        self.assertIn("fixture sentinel", " ".join(caught.exception.__notes__))

    def test_worker_error_fails_without_primary_error(self):
        with self.assertRaisesRegex(RuntimeError, "^trace fixture failed$") as caught:
            self.exercise(None)
        self.assertIsInstance(caught.exception.__cause__, ValueError)


if __name__ == "__main__":
    unittest.main()
