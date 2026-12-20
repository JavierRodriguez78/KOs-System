#!/usr/bin/env python3
"""Boot independent protected KOs guests with RTC and reference known by the host."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from browser_runtime_test import Probe, build
from context_menu_test import wait
from shell_scrollback_test import run

REF = "1709212440"  # 2024-02-29 13:14:00 UTC
SCENARIOS = (
    ("trusted", "2024-02-29T13:14:00", None),
    ("invalid", "2000-01-01T00:00:00", "HTTPS blocked: RTC invalid or unavailable"),
    ("drift", "2024-02-29T14:14:00", "HTTPS blocked: RTC skew or rollback"),
    ("unconfigured", "2024-02-29T13:14:00", "HTTPS blocked: no trusted UTC reference"),
)


class Clock(Probe):
    def __init__(self, binary, case):
        super().__init__(binary)
        self.name, self.base, self.error = case

    def qemu_args(self, _temp):
        return ["-rtc", f"base={self.base},clock=vm"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        type_text(f"run-kcc-user /home/users/0/utc.uelf {self.name}")
        key("ret")
        try:
            display = wait(lambda: (s if "WEB UTC PASS" in (s := screen()) else None),
                           f"protected UTC: {self.name}", 30)
        except RuntimeError as err:
            raise RuntimeError(screen()) from err
        if self.error and self.error not in display:
            raise RuntimeError(f"Missing UTC error: {self.error}\n{display}")


def iso_with_reference(iso, root):
    original = root / "grub.cfg"
    location = "/boot/grub/grub.cfg"
    subprocess.run(["xorriso", "-osirrox", "on", "-indev", iso,
                    "-extract", location, original], check=True, stdout=subprocess.DEVNULL)
    lines = original.read_text().splitlines()
    matching = [i for i, line in enumerate(lines)
                if line.lstrip().startswith(("multiboot /boot/mykernel.bin ",
                                            "multiboot2 /boot/mykernel.bin "))]
    if not matching or any("utc_reference=" in lines[i] for i in matching):
        raise RuntimeError("Unexpected boot configuration")
    for i in matching:
        lines[i] += f" utc_reference={REF}"
    config = root / "trusted-grub.cfg"
    config.write_text("\n".join(lines) + "\n")
    output = root / "utc.iso"
    subprocess.run(["xorriso", "-indev", iso, "-outdev", output, "-map", config,
                    location, "-boot_image", "any", "replay"], check=True, stdout=subprocess.DEVNULL)
    return output


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: browser_utc_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-web-utc-") as directory:
        root = Path(directory)
        binary = root / "utc.uelf"
        data = build(binary, "web_utc_probe.c", ("web_utc.c",))
        print(f"Static i386 UTC probe: {len(data)} bytes, no unresolved symbols", flush=True)
        with_ref = iso_with_reference(iso, root)
        for cpu in ("1", "4"):
            os.environ["KOS_QEMU_CPUS"] = cpu
            for case in SCENARIOS:
                with tempfile.TemporaryDirectory(prefix="kos-utc-vm-") as vm:
                    run(iso if case[0] == "unconfigured" else with_ref, seed, False,
                        Path(vm), scenario=Clock(binary, case))
                print(f"Protected UTC: PASS ({cpu} vCPU, {case[0]})", flush=True)
