#!/usr/bin/env python3
"""Verify absence of hardware seed and a separately compiled test selector."""
import os
from pathlib import Path
import sys
import subprocess
import tempfile

sys.dont_write_bytecode = True
from browser_runtime_test import Probe, build
from context_menu_test import wait
from shell_scrollback_test import run


class EntropyProbe(Probe):
    def __init__(self, binary, mode):
        super().__init__(binary)
        self.mode = mode

    def qemu_args(self, _temp):
        features = "max,rdseed=on,hypervisor=on" if self.mode in ("trusted", "untrusted") else "max,rdseed=off"
        return ["-cpu", features]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        type_text(f"run-kcc-user /home/users/0/entropy.uelf {self.mode}")
        key("ret")
        try:
            display = wait(lambda: (s if "WEB ENTROPY PASS" in (s := screen()) else None),
                           f"protected entropy: {self.mode}", 35)
        except RuntimeError as err:
            raise RuntimeError(screen()) from err
        expected = ("Trusted VM RDSEED requests succeeded" if self.mode == "trusted" else
                    "TLS blocked: no trusted entropy")
        if expected not in display:
            raise RuntimeError(display)


def authorized_iso(iso, root):
    original = root / "grub.cfg"
    location = "/boot/grub/grub.cfg"
    subprocess.run(["xorriso", "-osirrox", "on", "-indev", iso,
                    "-extract", location, original], check=True, stdout=subprocess.DEVNULL)
    lines = original.read_text().splitlines()
    matching = [i for i, line in enumerate(lines)
                if line.lstrip().startswith(("multiboot /boot/mykernel.bin ",
                                            "multiboot2 /boot/mykernel.bin "))]
    if not matching or any("entropy=" in lines[i] for i in matching):
        raise RuntimeError("Unexpected boot configuration")
    for i in matching:
        lines[i] += " entropy=rdseed-vm"
    config = root / "trusted-grub.cfg"
    config.write_text("\n".join(lines) + "\n")
    # These probes boot in BIOS QEMU. Replaying a hybrid rescue ISO can
    # produce overlapping GPT entries with xorriso 1.5.6. Build a fresh
    # BIOS image from the same kernel and explicitly authorized menu.
    tree = root / "trusted-tree"
    boot = tree / "boot"
    grub = boot / "grub"
    grub.mkdir(parents=True)
    (grub / "grub.cfg").write_bytes(config.read_bytes())
    subprocess.run(["xorriso", "-osirrox", "on", "-indev", iso,
                    "-extract", "/boot/mykernel.bin", boot / "mykernel.bin",
                    "-extract", "/LICENSE-lwIP.txt", tree / "LICENSE-lwIP.txt"],
                   check=True, stdout=subprocess.DEVNULL)
    output = root / "trusted.iso"
    subprocess.run(["grub-mkrescue", "-d", "/usr/lib/grub/i386-pc",
                    "--output", output, tree], check=True, stdout=subprocess.DEVNULL)
    return output


if __name__ == "__main__":
    if len(sys.argv) != 4 or sys.argv[3] not in ("production", "fixture", "vm"):
        raise SystemExit("usage: browser_entropy_test.py <iso> <seed> <production|fixture|vm>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    with tempfile.TemporaryDirectory(prefix="kos-entropy-") as directory:
        binary = Path(directory) / "entropy.uelf"
        data = build(binary, "web_entropy_probe.c", ("web_entropy.c",))
        print(f"Static i386 entropy probe: {len(data)} bytes, no unresolved symbols", flush=True)
        mode = sys.argv[3]
        trusted_iso = authorized_iso(iso, Path(directory)) if mode == "vm" else None
        for cpu in ("1", "4"):
            os.environ["KOS_QEMU_CPUS"] = cpu
            for case in (("untrusted", "trusted") if mode == "vm" else (mode,)):
                with tempfile.TemporaryDirectory(prefix="kos-entropy-vm-") as work:
                    run(trusted_iso if case == "trusted" else iso, seed, False,
                        Path(work), scenario=EntropyProbe(binary, case))
                print(f"Protected entropy: PASS ({cpu} vCPU, {case})", flush=True)
