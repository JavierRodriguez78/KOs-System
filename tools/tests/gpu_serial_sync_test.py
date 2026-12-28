import sys
import unittest
from pathlib import Path

sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
from ring3_gpu_bin_test import triangle_closed


class TriangleSerialSync(unittest.TestCase):
    def test_complete_record(self):
        self.assertTrue(triangle_closed("gputri: closed cleanly frames=27 (Ring 3)\n"))
        self.assertFalse(triangle_closed("gputri: closed cleanly frames=27 (Ring 3)"))

    def test_observed_smp_interleave(self):
        self.assertTrue(triangle_closed("gputri: cloUI: window closed\nsed cleanly frames=178 (Ring 3)\n"))
        self.assertTrue(triangle_closed("gputri: closed cleanly frames=1UI: window closed\n78 (Ring 3)\n"))
        self.assertFalse(triangle_closed("gputri: cloUI: window closed\nsed cleanly frames=178 (Ring 3)"))

    def test_no_success_from_unrelated_or_failed_records(self):
        for log in (
            "UI: window closed\n",
            "gputri: stopped with error frames=178 (Ring 3)\n",
            "gputri: cloUI: window minimized\nsed cleanly frames=178 (Ring 3)\n",
            "gputri: clo\nUI: window closed\nsed cleanly frames=178 (Ring 3)\n",
            "gputri: closed cleanly frames=178 (Ring 0)\n",
            "gputri: closed cleanly frames= (Ring 3)\n",
            "unrelated gputri: closed cleanly frames=178 (Ring 3)\n",
        ):
            with self.subTest(log=log):
                self.assertFalse(triangle_closed(log))


if __name__=="__main__":
    unittest.main()
