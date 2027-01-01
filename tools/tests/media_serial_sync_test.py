import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from ring3_media_test import keyboard_pcm_ok


MARKER = "ring3-media: keyboard event and PCM ok"
UI = "UI: window closed"


class MediaSerialSync(unittest.TestCase):
    def test_complete_record(self):
        self.assertTrue(keyboard_pcm_ok("boot\n" + MARKER + "\ncleanup\n"))
        self.assertFalse(keyboard_pcm_ok(MARKER))

    def test_observed_ci_interleave(self):
        self.assertTrue(keyboard_pcm_ok(
            "ring3-media: keyUI: window closed\nboard event and PCM ok\n"
            "ring3-media: user exception 6 reaped\n"
            "ring3-media: PASS (exit and fault cleanup)\n"
        ))
        for i in range(1, len(MARKER)):
            with self.subTest(split=i):
                self.assertTrue(keyboard_pcm_ok(MARKER[:i] + UI + "\n" + MARKER[i:] + "\n"))

    def test_deny_partial_or_unrelated_records(self):
        for log in (
            UI + "\n",
            "ring3-media: PASS (exit and fault cleanup)\n",
            "ring3-media: keyboard event and PCM failed\n",
            "ring3-media: keyUI: window closed\nboard event and PCM ok",
            "ring3-media: keyUI: window minimized\nboard event and PCM ok\n",
            "ring3-media: key\nUI: window closed\nboard event and PCM ok\n",
            "ring3-media: keyUI: window closed\nboardUI: window closed\n event and PCM ok\n",
            "unrelated " + MARKER + "\n",
            MARKER + " extra\n",
            "ring3-media: keyUI: window closed\nboard event and PCM failed\n",
        ):
            with self.subTest(log=log):
                self.assertFalse(keyboard_pcm_ok(log))


if __name__ == "__main__":
    unittest.main()
