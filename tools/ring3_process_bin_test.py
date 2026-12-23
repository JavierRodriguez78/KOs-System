#!/usr/bin/env python3
"""Exercise the installed, credential-scoped ps and threads programs."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import FG, glyph_text_origin, run

class Probe:
    def __init__(self, mode, graphical=False):
        self.mode = mode
        self.graphical = graphical

    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        images = {}
        for name in ("ps", "threads"):
            images[name] = subprocess.check_output(["mtype", "-i", str(disk), f"::/bin/{name}.uelf"])
            assert images[name][:7] == b"\x7fELF\x01\x01\x01"
        assert images["ps"] != images["threads"]
        if self.mode == "missing":
            for name in images:
                subprocess.run(["mdel", "-i", str(disk), f"::/bin/{name}.uelf"], check=True)
        if self.mode == "foreign":
            # Swapping the two valid ELF images must not grant either launch.
            for name, other in (("ps", "threads"), ("threads", "ps")):
                foreign = work / f"{name}.uelf"
                foreign.write_bytes(images[other])
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(foreign), f"::/bin/{name}.uelf"], check=True)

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

        def enter(command):
            type_text(command)
            key("ret")

        account, uid = "root", 0
        if self.mode == "user":
            enter("su user user")
            account, uid = "user", 1001
            wait(lambda: screen().rstrip().splitlines()[-1].startswith("user@kos:"), "user session")
        def command(line, marker):
            enter("clear")
            wait(lambda: not visible(marker), "fresh screen")
            enter(line)
            try:
                wait(lambda: visible(marker), f"{line}: {marker}", 30)
                if not self.graphical:
                    wait(lambda: screen().rstrip().splitlines()[-1].startswith(account + "@kos:") and
                         screen().rstrip().endswith(("#", "$")), "prompt returned", 20)
            except RuntimeError as err:
                if self.graphical:
                    qmp("screendump", filename="/tmp/kos-process-bin-failed.ppm")
                    raise
                raise RuntimeError(screen()) from err
            time.sleep(0.35)

        for name in ("ps", "threads"):
            for path in (name, f"/bin/{name}.uelf"):
                if self.mode in ("missing", "foreign"):
                    command(path, f"install matching /bin/{name}.uelf")
                    continue
                label = "processes" if name == "ps" else "threads"
                command(path, f"Own Ring 3 {label} | UID {uid} | count 1")
                if not self.graphical:
                    pattern = (r"^([0-9a-f]+) " if name == "threads" else r"^") + \
                              r"(2\d{9}) " + str(uid) + r" (\d+) running (\d+) " + name + r"$"
                    match = re.search(pattern, screen(), re.M)
                    assert match, screen()
                    if name == "threads":
                        tid, pid, core, _ticks = match.groups()
                        assert int(tid, 16) | 0x80000000 == int(pid)
                    else:
                        pid, core, _ticks = match.groups()
                    assert int(core) < int(os.environ["KOS_QEMU_CPUS"])
                    assert 0x80000000 < int(pid) <= 0xffffffff
                    assert "Task List" not in screen()
            if self.mode not in ("missing", "foreign"):
                command(name + " invalid", f"Usage: {name}")
        if self.mode not in ("missing", "foreign") and not self.graphical:
            command("top -n 1", "Own Ring 3 processes | sample 1")
            assert re.search(r"\n2\d{9} +(?:--|\d+) +\d+ +running +top\n", screen()), screen()

if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)
    for count in counts:
        os.environ["KOS_QEMU_CPUS"] = str(count)
        for mode, gui in (("normal", False), ("normal", True), ("missing", False),
                          ("foreign", False), ("user", False)):
            with tempfile.TemporaryDirectory(prefix="kos-process-bin-") as raw:
                run(iso, seed, gui, Path(raw), scenario=Probe(mode, gui))
            print(f"Installed process lists: PASS ({count} vCPU, {mode}, {'GUI' if gui else 'text'})", flush=True)
