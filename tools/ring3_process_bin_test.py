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
from shell_scrollback_test import (FG, TAB_ACCENT, TAB_WIDTH, focused_terminal_input,
                                  glyph_text_origin, run, submit_terminal_command,
                                  TextProcessSession, vga_text)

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
            return vga_text(self.vga.read_bytes())

        def visible(text):
            if not self.graphical:
                return text in screen()
            frame = shot()
            return glyph_text_origin(frame, text, FG) or (
                len(text) > 5 and glyph_text_origin(frame, text[1:], FG))

        session = None if self.graphical else TextProcessSession(screen, type_text, key)
        first_tab = None
        if self.graphical:
            # Do not let the mouse sprite obscure exact glyph/cursor checks.
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": 0}},
                {"type": "abs", "data": {"axis": "y", "value": 0}},
            ])

            def gui_prompt():
                frame = shot()
                w, _, rgb = frame
                offset = rgb.find(TAB_ACCENT * (TAB_WIDTH - 1))
                if offset < 0:
                    return None
                pos = (offset // 3 % w, offset // 3 // w)
                return pos if focused_terminal_input(frame, pos, 0, "") else None
            first_tab = wait(gui_prompt, "focused process-list terminal")
        uid = 0
        if self.mode == "user":
            session.switch_to_user()
            uid = 1001
        def command(line, marker):
            if session:
                try:
                    session.command(line, marker)
                except RuntimeError as err:
                    raise RuntimeError(screen()) from err
                return
            try:
                submit_terminal_command(shot, type_text, key, first_tab, 0, "clear")
                wait(lambda: not visible(marker) and focused_terminal_input(
                    shot(), first_tab, 0, ""), "fresh screen and focused prompt")
                submit_terminal_command(shot, type_text, key, first_tab, 0, line)
                wait(lambda: visible(marker), f"{line}: {marker}", 30)
                wait(lambda: focused_terminal_input(shot(), first_tab, 0, ""),
                     "process-list prompt returned", 20)
            except RuntimeError:
                qmp("screendump", filename="/tmp/kos-process-bin-failed.ppm")
                raise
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
                              r"(2\d{9}) " + str(uid) + r" (\d+) (?:any|mig|\d+) running (\d+) " + name + r"$"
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
            assert re.search(r"\n2\d{9} +(?:--|\d+) +\d+ +(?:any|mig|\d+) +running +top\n", screen()), screen()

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
