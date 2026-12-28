#!/usr/bin/env python3
"""Exercise the actual protected cube3d command on a disposable disk.

Default: no 3D device. Explicit profiles display, virgl, scanout exercise
2D-only, VirGL read-back and VirGL direct presentation respectively.
The host renderer is reported separately from the guest device selection.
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
from shell_scrollback_test import run, glyph_text_origin


class Probe:
    persist_scratch = True

    def __init__(self, mode):
        self.mode = mode
        self.display = "egl-headless" if mode in ("virgl", "scanout") else "none"

    def prepare(self, disk, work):
        self.disk, self.serial = disk, work / "serial.log"
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)

    def qemu_args(self, _work):
        if self.mode == "virgl":
            return ["-device", "virtio-gpu-gl-pci"]
        if self.mode == "scanout":
            return ["-vga", "none", "-device", "virtio-vga-gl"]
        if self.mode == "display":
            return ["-device", "virtio-gpu-pci"]
        return []

    def exercise(self, shot, qmp, type_text, key):
        def log():
            return self.serial.read_text(errors="replace")

        def command(line):
            time.sleep(.65)
            type_text(line)
            key("ret")

        def inventory():
            at = len(log())
            command("gpuinfo")
            wait(lambda: "gpuinfo: inventory complete (Ring 3)" in log()[at:],
                 "protected GPU inventory", 45)
            result = re.search(r"gpuinfo: state=(\S+) contexts=(\d+) resources=(\d+) resource_kib=(\d+)", log()[at:])
            assert result, log()[at:]
            time.sleep(.75)
            return result[1], *(int(v) for v in result.groups()[1:])

        def read_result(name):
            result = subprocess.run(["mtype", "-i", str(self.disk), "::/home/users/0/" + name],
                                    capture_output=True, text=True)
            line = result.stdout
            if result.returncode or not line.endswith("\n") or "lost=" not in line:
                return None
            assert line.startswith("cube3d size=") and len(line.splitlines()) == 1, line
            # device name is the final field and can contain spaces.
            fields, separator, device = line.rstrip("\n").partition(" device=")
            assert separator and device, line
            return dict(dict(word.split("=", 1) for word in fields.split()[1:]), device=device)

        def bench(option, name, backend, frames):
            assert not read_result(name), "stale benchmark result"
            command(f"cube3d 160 120 {option} --bench 3 --log /home/users/0/{name}")
            result = wait(lambda: read_result(name), f"completed {option or 'auto'} frame log", 65)
            assert result["size"] == "160x120", result
            assert result["backend"] == backend and result["frames"] == frames, result
            assert int(result["count"]) > 0 and int(result["ms"]) > 0 and result["lost"] == "0", result
            print(f"cube3d {option or 'auto'}: {result}", flush=True)
            assert inventory() == before, "cube3d leaked device resources"

        hardware = self.mode in ("virgl", "scanout")
        expected = "ready-3d" if hardware else "display-only-or-failed" if self.mode == "display" else "absent"
        before = inventory()
        assert before[0] == expected, before
        if hardware:
            renderer = re.search(r'virtio-gpu\.host-renderer: "([^"]+)"', log())
            assert renderer, "missing VirGL renderer report"
            print("Host renderer reported by QEMU:", renderer[1], flush=True)
        frames = "device" if self.mode == "scanout" else "copied" if hardware else "memory"
        bench("", "cubauto.txt", "device" if hardware else "cpu", frames)
        bench("--software", "cubsoft.txt", "cpu", "memory")
        if hardware:
            bench("--hardware", "cubhard.txt", "device", frames)
            # Per-draw readback is not supported by the protected adapter.
            bench("--copy", "cubcopy.txt", "cpu", "memory")
            if self.mode == "virgl":
                # VGA plus VirGL permits QMP to capture the actual pixels.
                # Exercise the interactive command and its texture toggle,
                # not just the timed logging path.
                def visible_texture():
                    return bytes.fromhex("ecece2") * 7 in shot()[2]
                command("cube3d --hardware")
                wait(visible_texture, "hardware textured cube visible", 35)
                key("t")
                wait(lambda: not visible_texture(), "hardware texture toggle", 20)
                key("t")
                wait(visible_texture, "hardware texture restored", 20)
                key("esc")
                wait(lambda: not visible_texture(), "hardware cube closed", 20)
                time.sleep(.8)
                assert inventory() == before
                command("cube3d --hardware --copy")
                wait(lambda: glyph_text_origin(shot(), "no renderer (hardware mode)"),
                     "unsupported per-draw readback rejected", 25)
                assert inventory() == before
        else:
            command("cube3d --hardware")
            wait(lambda: glyph_text_origin(shot(), "no renderer (hardware mode)"),
                 "strict hardware mode rejected", 25)
            assert inventory() == before
        print("GPU resource baseline restored:", before, flush=True)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    modes = sys.argv[3:] or ["graphics"]
    assert all(m in ("graphics", "display", "virgl", "scanout") for m in modes)
    counts = [os.environ["KOS_QEMU_CPUS"]] if "KOS_QEMU_CPUS" in os.environ else ["1", "4"]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"] = cpus
        for mode in modes:
            with tempfile.TemporaryDirectory(prefix="kos-cube3d-") as work:
                run(iso, seed, True, Path(work), scenario=Probe(mode))
            print(f"Protected cube3d {mode}: PASS ({cpus} vCPU)", flush=True)
