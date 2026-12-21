#!/usr/bin/env python3
"""Verify home navigation and the prompt in both terminals on disposable disks."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from shell_scrollback_test import glyph_text_origin, run, wait


class Home:
    def __init__(self, graphical):
        self.graphical = graphical

    def prepare(self, disk, temp):
        self.vga = temp / "home-vga.bin"
        for path in ("::/home/users", "::/home/users/0", "::/home/users/0/projects"):
            if subprocess.run(["mdir", "-i", str(disk), path], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), path], check=True)

    def qemu_args(self, _temp):
        return []

    def exercise(self, shot, q, type_text, key):
        yellow = bytes.fromhex("ffff55")

        def command(text):
            for i, part in enumerate(text.split("~")):
                if i:
                    key("shift", "grave_accent")
                type_text(part)
            key("ret")

        def screen():
            q("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return [data[i:i + 80].decode("ascii", "replace").rstrip(" \0")
                    for i in range(0, len(data), 80)]

        command("cd ~/projects")
        wait(lambda: glyph_text_origin(shot(), "projects", yellow) if self.graphical
             else "root@kos:~/projects#" in screen(), "private subdirectory prompt")
        command("cd ~")
        wait(lambda: glyph_text_origin(shot(), "~", yellow) if self.graphical
             else "root@kos:~#" in screen(), "private home prompt")
        command("pwd")
        wait(lambda: glyph_text_origin(shot(), "home/users/0") if self.graphical
             else "/home/users/0" in screen(), "canonical working directory")


if __name__ == "__main__":
    iso, seed = [Path(arg).resolve(strict=True) for arg in sys.argv[1:3]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        for graphical in (False, True):
            with tempfile.TemporaryDirectory(prefix="kos-user-home-") as directory:
                run(iso, seed, graphical, Path(directory), scenario=Home(graphical))
            mode = "Graphical" if graphical else "Text"
            print(f"{mode} home shortcut: PASS ({cpus} vCPU)", flush=True)
