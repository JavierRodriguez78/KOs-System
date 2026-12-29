#!/usr/bin/env python3
"""Exercise the private native-queue simulator in the real graphical service loop."""
import os
import sys
import subprocess
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
from context_menu_test import wait
from ring3_gpu_bin_test import triangle_closed
from shell_scrollback_test import (
    run, TAB_ACCENT, TAB_WIDTH, focused_terminal_input, submit_terminal_command,
)

SATURATED = "native-queue-desktop: saturated (8/8)"
INPUT_PASS = "native-queue-desktop: actual window lifecycle during saturated queue PASS"
QUEUE_PASS = "native-queue-desktop: delayed fence + cancel + loss/quarantine + late timeout + IRQ-on PASS"


class Probe:
    display = "none"

    def prepare(self, disk, work):
        self.serial = work / "serial.log"
        marker = work / "GPUQ302.TST"
        marker.write_bytes(b"QUEUE302")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(marker), "::/etc/GPUQ302.TST"], check=True)

    def qemu_args(self, _):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def log():
            return self.serial.read_text(errors="replace")

        def first_tab():
            frame = shot()
            w, _, rgb = frame
            needle = TAB_ACCENT * (TAB_WIDTH - 1)
            offset = rgb.find(needle)
            while offset >= 0:
                if offset % 3 == 0:
                    pos = (offset // 3 % w, offset // 3 // w)
                    if focused_terminal_input(frame, pos, 0, ""):
                        return pos
                offset = rgb.find(needle, offset + 1)
            return None

        def triangle():
            w, _, rgb = shot()
            needle = bytes.fromhex("36c8f2") * 10
            offset = rgb.find(needle)
            while offset >= 0:
                if offset % 3 == 0:
                    return (offset // 3 % w, offset // 3 // w)
                offset = rgb.find(needle, offset + 1)
            return None

        first = wait(first_tab, "focused desktop terminal")
        wait(lambda: SATURATED in log(), "queue saturated in real GUI service")
        # No GPU hardware is used by this probe; a normal isolated Ring 3
        # CPU triangle demonstrates the desktop still handles real input.
        mark = len(log())
        submit_terminal_command(shot, type_text, key, first, 0, "gputri --software")
        wait(lambda: "gputri: window=" in log()[mark:], "launch triangle while queue full", 30)
        wait(triangle, "triangle visible while queue full", 30)
        assert INPUT_PASS not in log() and QUEUE_PASS not in log(), log()
        key("spc")
        wait(lambda: not triangle(), "real input hides triangle while queue full", 15)
        key("spc")
        wait(triangle, "real input restores triangle while queue full", 15)
        assert INPUT_PASS not in log() and QUEUE_PASS not in log(), log()
        key("esc")
        wait(lambda: triangle_closed(log()[mark:]), "triangle exits", 20)
        wait(lambda: not triangle(), "window closes", 20)
        wait(lambda: INPUT_PASS in log() and QUEUE_PASS in log(), "queue cancellation and recovery", 20)
        wait(lambda: focused_terminal_input(shot(), first, 0, ""), "terminal remains responsive")
        # Verify a second command reaches the user-mode shell after recovery.
        end = len(log())
        submit_terminal_command(shot, type_text, key, first, 0, "gpuinfo")
        wait(lambda: "inventory complete (Ring 3)" in log()[end:], "inventory after simulated reset", 30)
        assert "native MMIO/DMA not initialized" in log()[end:], log()[end:]
        print("native queue desktop: real Ring 3 draw/hide/show/close; full queue, recovery and responsive shell PASS", flush=True)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with tempfile.TemporaryDirectory(prefix="kos-native-queue-desktop-") as work:
            run(iso, seed, True, Path(work), scenario=Probe())
        print(f"native queue desktop: PASS ({cpus} vCPU)", flush=True)
