#!/usr/bin/env python3
"""Verify wait duration, actual shell yield, direct files, and cancellation."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import switch_account
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import FG, glyph_text_origin, run

class Probe:
    def __init__(self, mode, graphical=False):
        self.mode = mode
        self.graphical = graphical

    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        images = {name: subprocess.check_output(["mtype", "-i", str(disk), f"::/bin/{name}.uelf"])
                  for name in ("sleep", "yield")}
        assert images["sleep"] != images["yield"]
        assert all(image[:7] == b"\x7fELF\x01\x01\x01" for image in images.values())
        if self.mode == "missing":
            for name in images:
                subprocess.run(["mdel", "-i", str(disk), f"::/bin/{name}.uelf"], check=True)
        if self.mode == "foreign":
            for name, other in (("sleep", "yield"), ("yield", "sleep")):
                file = work / f"{name}.uelf"
                file.write_bytes(images[other])
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(file), f"::/bin/{name}.uelf"], check=True)

    def qemu_args(self, _work):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def visible(text):
            if not self.graphical:
                return text in screen()
            frame = shot()
            return glyph_text_origin(frame, text, FG) or (
                len(text) > 5 and glyph_text_origin(frame, text[1:], FG))

        def enter(line):
            type_text(line)
            key("ret")

        account = "root"
        if self.mode == "user":
            switch_account(enter,screen,"user","user")
            account = "user"
            wait(lambda: screen().rstrip().splitlines()[-1].startswith("user@kos:"), "user session")

        def prompt():
            return (screen().rstrip().splitlines()[-1].startswith(account + "@kos:") and
                    screen().rstrip().endswith(("#", "$")))

        def fresh(marker):
            enter("clear")
            wait(lambda: not visible(marker), "fresh screen")
            if self.graphical:
                wait(lambda: glyph_text_origin(shot(), "@kos:", FG), "redrawn prompt")
                time.sleep(0.4)
            else:
                wait(prompt, "redrawn prompt")

        def type_line(line):
            type_text(line)
            if self.graphical:
                try:
                    wait(lambda: glyph_text_origin(shot(), line, FG), "complete input echo", 3)
                except RuntimeError:
                    for _ in range(len(line) + 1):
                        key("backspace")
                    type_text(line)
                    wait(lambda: glyph_text_origin(shot(), line, FG), "complete retyped input", 5)

        def command(line, marker, seconds=30):
            fresh(marker)
            type_line(line)
            start = time.monotonic()
            key("ret")
            try:
                wait(lambda: visible(marker), f"{line}: {marker}", seconds)
                if not self.graphical:
                    wait(prompt, "prompt returned", 20)
            except RuntimeError as err:
                if self.graphical:
                    qmp("screendump", filename=f"/tmp/kos-sleep-yield-failed-{os.environ['KOS_QEMU_CPUS']}.ppm")
                    raise
                raise RuntimeError(screen()) from err
            elapsed = time.monotonic()-start
            time.sleep(0.35)
            return elapsed

        # A missing or replaced child binary cannot change the shell's own
        # yield semantics or fall back to a legacy program.
        command("yield", "yield: shell resumed")
        if self.mode in ("missing", "foreign"):
            command("sleep 20", "install matching /bin/sleep.uelf")
            command("/bin/sleep.uelf 20", "install matching /bin/sleep.uelf")
            command("/bin/yield.uelf", "install matching /bin/yield.uelf")
            return

        command("/bin/yield.uelf", "yield: child resumed")
        command("yield extra", "Usage: yield")
        command("/bin/yield.uelf extra", "Usage: /bin/yield.uelf")
        command("sleep 0", "sleep: completed")
        elapsed = command("sleep 1250", "sleep: completed")
        assert elapsed >= 1.1, elapsed
        command("/bin/sleep.uelf 40", "sleep: completed")
        for bad in ("sleep", "sleep -1", "sleep 60001", "sleep 1x", "sleep 1 extra"):
            command(bad, "Usage: sleep")

        if self.graphical:
            tabs = ProgressTabs(shot, qmp, type_text, key)
            tabs.prepare_second()
            fresh("sleep: completed")
            type_line("sleep 60000")
            key("ret")
            time.sleep(0.5)
            tabs.select(1, prompt=True)
            command("ps", "Own Ring 3 processes | UID 0 | count 2")
            assert visible("waiting")
            command("yield", "yield: shell resumed")
            command("/bin/yield.uelf", "yield: child resumed")
            command("free", "memory (KiB):")
            key("ctrl", "c")   # other tab: must not cancel the sleeping peer
            time.sleep(0.4)
            command("ps", "Own Ring 3 processes | UID 0 | count 2")
            tabs.select(0)
            assert not visible("sleep: completed")
        else:
            fresh("sleep: completed")
            type_line("sleep 60000")
            key("ret")
            time.sleep(0.6)
            assert not prompt(), screen()
        key("ctrl", "c")
        wait(lambda: visible("stopped (Ctrl+C)"), "foreground sleeper cancelled", 15)
        if not self.graphical:
            wait(prompt, "prompt returned", 15)
        time.sleep(0.4)
        command("free", "memory (KiB):")

if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)
    for count in counts:
        os.environ["KOS_QEMU_CPUS"] = str(count)
        for mode, gui in (("normal", False), ("normal", True), ("missing", False),
                          ("foreign", False), ("user", False)):
            with tempfile.TemporaryDirectory(prefix="kos-sleep-yield-") as raw:
                run(iso, seed, gui, Path(raw), scenario=Probe(mode, gui))
            print(f"Installed sleep/yield: PASS ({count} vCPU, {mode}, {'GUI' if gui else 'text'})", flush=True)
