#!/usr/bin/env python3
"""Check the legacy-only hardware commands at both real console entry points."""
from pathlib import Path
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin, run


class HardwareDiagnostics:
    def __init__(self, graphical, legacy):
        self.graphical = graphical
        self.legacy = legacy

    def prepare(self, _disk, work):
        self.vga = work / "vga.bin"
        self.serial = work / "serial.log"

    def qemu_args(self, _work):
        return ["-netdev", "user,id=diagnostics,restrict=on", "-device", "e1000,netdev=diagnostics",
                "-audiodev", "none,id=diag_audio", "-device", "intel-hda",
                "-device", "hda-duplex,audiodev=diag_audio"]

    def exercise(self, shot, q, type_text, key):
        def shown(value):
            if self.graphical:
                # The left border can clip the first pixel column of a line.
                return glyph_text_origin(shot(), value[1:])
            q("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            return value.encode("ascii") in self.vga.read_bytes()[::2]

        def expect(command, result):
            time.sleep(0.35)
            type_text(command)
            key("ret")
            wait(lambda: shown(result), result, 25)

        def snapshot_logged():
            return "e1000: RX register snapshot" in self.serial.read_text(errors="replace")

        if self.legacy:
            expect("/bin/rxsnap.uelf", "rxsnap: redacted software counters only")
            assert not snapshot_logged()
            expect("rxsnap", "Snapshot logged to kernel logger")
            wait(snapshot_logged, "e1000 driver snapshot")
            expect("hdainfo", "HDA 1.0")
            expect("hdatone 440x 150", "usage: hdatone")
            expect("hdatone 440 150", "7200 frames written")
        else:
            expect("rxsnap", "rxsnap: redacted software counters only")
            expect("hdainfo", "hdainfo: LEGACY only")
            expect("hdatone 440 150", "hdatone: LEGACY only")
            assert not shown("7200 frames written") and not snapshot_logged()
            expect("audiodemo play 440 150", "played 7200 frames")
        print(f"Hardware diagnostics: PASS ({'graphics' if self.graphical else 'text'}, "
              f"{'legacy' if self.legacy else 'protected'})", flush=True)


if __name__ == "__main__":
    if len(sys.argv) not in (3, 5):
        raise SystemExit("usage: ring3_hardware_diagnostics_test.py ISO SEED [text|graphics protected|legacy]")
    iso, seed = map(Path, sys.argv[1:3])
    cases = [(False, False), (True, False), (False, True), (True, True)]
    if len(sys.argv) == 5:
        mode, boot = sys.argv[3:]
        if mode not in ("text", "graphics") or boot not in ("protected", "legacy"):
            raise SystemExit("invalid console or boot mode")
        cases = [(mode == "graphics", boot == "legacy")]
    for graphical, legacy in cases:
        with tempfile.TemporaryDirectory(prefix="kos-hw-diag-") as directory:
            run(iso, seed, graphical, Path(directory),
                scenario=HardwareDiagnostics(graphical, legacy), legacy=legacy)
