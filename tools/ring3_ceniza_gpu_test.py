#!/usr/bin/env python3
"""Real KCC Ceniza: default large client, backend selection and clean exit.

Modes: cpu (default), virgl (copy-back), scanout (direct). VirGL profiles
require an EGL/GL host; set GALLIUM_DRIVER/LD_LIBRARY_PATH externally to use
the intended host renderer. This tests the guest path, not physical-GPU
utilization. The game is first compiled by KCC from the seed's own sources.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin, run

USER_ELF = "/home/users/0/ceniza.uelf"


class Probe:
    persist_scratch = True

    def __init__(self, mode, elf):
        self.mode = mode
        self.elf = elf
        self.display = "none" if mode == "cpu" else "egl-headless"

    def prepare(self, disk, work):
        self.disk = disk
        self.serial = work / "serial.log"
        self.work = work
        for name in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", str(disk), name], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), name], check=True)
        if self.elf.exists():
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(self.elf), "::" + USER_ELF], check=True)

    def qemu_args(self, _):
        if self.mode == "virgl":
            return ["-device", "virtio-gpu-gl-pci"]
        if self.mode == "scanout":
            return ["-vga", "none", "-device", "virtio-vga-gl"]
        return []

    def exercise(self, shot, q, type_text, key):
        def log():
            return self.serial.read_text(errors="replace")

        def command(line):
            time.sleep(.65)
            at = len(log())
            type_text(line)
            key("ret")
            return at

        def shown(value, seconds=30):
            return wait(lambda: glyph_text_origin(shot(), value), value, seconds)

        def color_count(color):
            # The game's saturated orange title and green health are unique
            # to its rendered frames. Count only complete RGB pixels.
            _, _, rgb = shot()
            return rgb.count(bytes.fromhex(color))

        def inventory():
            off = command("gpuinfo")
            wait(lambda: "inventory complete (Ring 3)" in log()[off:], "GPU inventory", 45)
            m = re.search(r"gpuinfo: state=(\S+) contexts=(\d+) resources=(\d+) resource_kib=(\d+)", log()[off:])
            assert m, log()[off:]
            return m[1], int(m[2]), int(m[3]), int(m[4])

        # Compile from the actual source on the first guest, not a host-
        # linked substitute. Subsequent profiles use the exact same bytes.
        if not self.elf.exists():
            command("cd /home/examples/ceniza")
            command("kcc-user --project -o " + USER_ELF + " ./ceniza.c")
            shown("ceniza.uelf (", 180)
            data = subprocess.check_output(["mtype", "-i", str(self.disk), "::" + USER_ELF])
            assert data[:7] == b"\x7fELF\x01\x01\x01", data[:16]
            self.elf.write_bytes(data)
            print("Ceniza compiled by KCC:", len(data), "bytes", flush=True)

        before = inventory()
        gpu = self.mode != "cpu"
        assert before[0] == ("ready-3d" if gpu else "absent"), before
        # Default mode (no --hardware) must make the right choice.
        summary_path = "/home/users/0/czauto.txt"
        at = command("run-kcc-user " + USER_ELF + " --nosound --log " + summary_path)
        if gpu:
            wait(lambda: re.search(r"gfx3d: thread \d+, 640x480 with depth: virtio-gpu \(virgl\) draws", log()[at:]),
                 "large VirGL context for the AUTO game", 60)
            route = "the desktop shows its frames without a copy" if self.mode == "scanout" else "each frame is read back"
            assert route in log()[at:], log()[at:]

        capture = True
        try:
            shot()
        except RuntimeError as err:
            if self.mode != "scanout" or "no surface" not in str(err):
                raise
            capture = False

        if capture:
            wait(lambda: color_count("e07020") > 1000, "Ceniza rendered large title", 90)
            q("screendump", filename=str(self.work / "ceniza-title.ppm"))
            key("ret")
            wait(lambda: color_count("70e070") > 40 and color_count("e0e0d0") >= 8,
                 "Ceniza renders gameplay and HUD", 60)
            q("screendump", filename=str(self.work / "ceniza-play.ppm"))
            key("esc")
            wait(lambda: color_count("e07020") > 1000, "game returns to title", 60)
            key("esc")
            wait(lambda: color_count("e07020") < 1000, "game window closes", 60)
            shown("640x480, drawn by the " + ("GPU" if gpu else "CPU"))
            shown("frames in")
        else:
            # EGL headless with GPU scanout may not export a QMP surface.
            # Wait through title/gameplay, then the compositor's close event;
            # logs can prove context selection/cleanup but not visual pixels.
            time.sleep(20)
            key("ret")
            time.sleep(12)
            key("esc")
            time.sleep(3)
            key("esc")
            wait(lambda: "UI: window closed" in log()[at:], "direct-scanout window closes", 40)
            print("Direct-scanout context/close evidence only; no QMP surface", flush=True)

        def summary():
            p = subprocess.run(["mtype", "-i", str(self.disk), "::" + summary_path],
                               capture_output=True, text=True)
            return p.stdout if p.returncode == 0 and p.stdout.endswith("\n") else None
        result = wait(summary, "completed Ceniza frame summary", 45)
        m = re.fullmatch(r"ceniza size=640x480 renderer=(GPU|CPU) frames=(\d+) lost=0 code=0\n", result)
        assert m and m[1] == ("GPU" if gpu else "CPU") and int(m[2]) > 1, result
        print(result.strip(), flush=True)
        assert "loses its 3D device" not in log()[at:], log()[at:]
        after = inventory()
        assert after == before, (before, after)
        print("Ceniza resources before/after:", before, after, flush=True)

        if capture:
            # Explicit CPU remains selectable even with VirGL available.
            at = command("run-kcc-user " + USER_ELF + " 320 240 --software --nosound")
            wait(lambda: color_count("e07020") > 300, "small CPU title", 60)
            key("esc")
            wait(lambda: color_count("e07020") < 300, "small CPU window closes", 45)
            shown("320x240, drawn by the CPU")
            assert "virtio-gpu (virgl) draws" not in log()[at:], log()[at:]
            assert inventory() == before
            if not gpu:
                at = command("run-kcc-user " + USER_ELF + " --hardware --nosound")
                shown("no renderer: no 3D device")
                assert not color_count("e07020") > 300
                assert inventory() == before


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    modes = sys.argv[3:] or ["cpu"]
    assert all(mode in ("cpu", "virgl", "scanout") for mode in modes)
    path = os.environ.get("KOS_CENIZA_EVIDENCE")
    with tempfile.TemporaryDirectory(prefix="kos-ceniza-") as tmp:
        evidence = Path(path) if path else Path(tmp)
        evidence.mkdir(parents=True, exist_ok=True)
        # Do not silently use a stale ELF from an older evidence directory.
        # An explicit reuse flag permits an already compiled test binary for
        # separately invoked GPU profiles, as a diagnostic only.
        elf = evidence / "ceniza.uelf" if os.environ.get("KOS_CENIZA_REUSE_ELF") == "1" else Path(tmp) / "ceniza.uelf"
        if os.environ.get("KOS_CENIZA_REUSE_ELF") == "1":
            assert elf.is_file(), elf
        for mode in modes:
            with tempfile.TemporaryDirectory(prefix="kos-ceniza-" + mode + "-") as work:
                work = Path(work)
                try:
                    run(iso, seed, True, work, scenario=Probe(mode, elf))
                finally:
                    for name in ("serial.log", "ceniza-title.ppm", "ceniza-play.ppm"):
                        source = work / name
                        if source.exists():
                            (evidence / (mode + "-" + name)).write_bytes(source.read_bytes())
                if elf.is_file() and elf != evidence / "ceniza.uelf":
                    (evidence / "ceniza.uelf").write_bytes(elf.read_bytes())
                print("Ceniza", mode, "PASS (" + os.environ.get("KOS_QEMU_CPUS", "2") + " vCPU)", flush=True)
