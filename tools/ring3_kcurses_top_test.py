#!/usr/bin/env python3
"""Exercise the shared kcurses surface and scoped foreground input."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import run


class TextProbe:
    def __init__(self, mode="normal"):
        self.mode = mode

    def prepare(self, disk, root):
        self.vga = root / "cells.bin"
        image = subprocess.check_output(["mtype", "-i", str(disk), "::/bin/kcurses.uelf"])
        assert image[:7] == b"\x7fELF\x01\x01\x01"
        if self.mode == "missing":
            subprocess.run(["mdel", "-i", str(disk), "::/bin/kcurses.uelf"], check=True)
        elif self.mode == "foreign":
            foreign = root / "foreign.uelf"
            foreign.write_bytes(subprocess.check_output(
                ["mtype", "-i", str(disk), "::/bin/traceroute.uelf"]))
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(foreign), "::/bin/kcurses.uelf"], check=True)
        else:
            for folder in ("::/home/users", "::/home/users/0"):
                if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                    subprocess.run(["mmd", "-i", str(disk), folder], check=True)
            private = root / "kcurses.uelf"
            private.write_bytes(image)
            subprocess.run(["mcopy", "-i", str(disk), str(private), "::/home/users/0/kcurses.uelf"], check=True)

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
        commands = ("kcurses", "kcurses_demo", "kcursers_demo", "/bin/kcurses.uelf")
        if self.mode != "normal":
            for name in commands:
                command(name)
                wait(lambda: "install matching" in screen().rsplit("#" + name, 1)[-1] and
                     screen().rstrip().endswith("root@kos:/#"),
                     f"{name} refuses {self.mode} installed executable", 20)
                assert "KOs kcurses | Ring 3" not in screen()
            command("echo shell-ready")
            visible("shell-ready")
            return
        command("/home/users/0/kcurses.uelf")
        visible("missing or unmarked KCC build")
        command("kcurses --help")
        visible("Usage: kcurses (Ring 3 console demo)")
        for name, quit_key in zip(commands, ("q", "ret", "f10", "q")):
            command(name)
            visible("KOs kcurses | Ring 3")
            visible("Pulsa Q o Intro.")
            key(quit_key)
            wait(lambda: "kcursers: fin" in screen() and "KOs kcurses | Ring 3" not in screen(),
                 f"{name} closes its own panel")
            if name == "kcurses":
                visible("beforekc")
            time.sleep(0.35)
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
        visible("kcursers_demo.elf: command not found")


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    assert subprocess.check_output(["mtype", "-i", str(seed), "::/bin/kcurses.uelf"])[:4] == b"\x7fELF"
    for filename in ("kcursers_demo.elf", "kcurses_demo.uelf", "kcursers_demo.uelf", "kcursers.elf"):
        catalog = subprocess.run(["mdir", "-i", str(seed), f"::/bin/{filename}"], capture_output=True)
        if catalog.returncode == 0 or b"not found" not in catalog.stderr.lower():
            raise RuntimeError(f"Unexpected duplicate or legacy image: {filename}")
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        for graphical, mode in ((False, "text"), (True, "demo"), (True, "top")):
            with tempfile.TemporaryDirectory(prefix="kos-kcurses-") as work:
                run(iso, seed, graphical, Path(work), demo=mode == "demo",
                    top_panel=mode == "top", scenario=TextProbe() if mode == "text" else None)
        for mode in ("missing", "foreign"):
            with tempfile.TemporaryDirectory(prefix="kos-kcurses-denied-") as work:
                run(iso, seed, False, Path(work), scenario=TextProbe(mode))
        print(f"Ring 3 kcurses/top: PASS ({cpus} vCPU, text and graphical terminal)", flush=True)
