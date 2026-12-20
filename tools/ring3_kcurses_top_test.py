#!/usr/bin/env python3
"""Exercise the shared kcurses surface and scoped foreground input."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import run


class TextProbe:
    def prepare(self, _disk, root):
        self.vga = root / "cells.bin"

    def qemu_args(self, _root):
        return []

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(text):
            type_text(text)
            key("ret")

        def visible(text):
            try:
                return wait(lambda: text in screen(), text, 20)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err

        visible("root@kos:")
        command("echo beforekc")
        visible("beforekc")
        command("kcurses")
        visible("KOs kcurses | Ring 3")
        visible("Pulsa Q o Intro.")
        key("q")
        visible("kcursers: fin")
        visible("beforekc")
        command("top")
        visible("KOs top | Ring 3")
        visible("CPU0")
        visible("Mem ")
        visible("F1 Help")
        key("f6")
        visible("Sort: PID")
        key("f4")
        visible("Filter:")
        type_text("nonmatch")
        key("ret")
        visible("No matching processes")
        key("esc")
        key("f1")
        visible("Only processes owned by your UID")
        key("f10")
        wait(lambda: "root@kos:" in screen() and "KOs top | Ring 3" not in screen(),
             "top restores its foreground console")
        command("top -n 2 -d 1")
        visible("Own Ring 3 processes | sample 2")
        command("kcursers_demo.elf")
        visible("Ring 0 programs are disabled")


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    catalog = subprocess.run(["mdir", "-i", str(seed), "::/bin/kcursers_demo.elf"],
                             capture_output=True)
    if catalog.returncode == 0 or b"not found" not in catalog.stderr.lower():
        raise RuntimeError("The old Ring 0 demo is still on the new disk")
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        for graphical, mode in ((False, "text"), (True, "demo"), (True, "top")):
            with tempfile.TemporaryDirectory(prefix="kos-kcurses-") as work:
                run(iso, seed, graphical, Path(work), demo=mode == "demo",
                    top_panel=mode == "top", scenario=TextProbe() if mode == "text" else None)
        print(f"Ring 3 kcurses/top: PASS ({cpus} vCPU, text and graphical terminal)", flush=True)
