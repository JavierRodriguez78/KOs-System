#!/usr/bin/env python3
"""SMBIOS discovery in QEMU (#328).

Boots the normal ISO under SeaBIOS with both entry point types (32-bit "_SM_"
and 64-bit "_SM3_"), 128 MiB and 1 GiB of RAM,
1 and 4 vCPUs. SeaBIOS keeps a small table in the F segment; 4 KiB of OEM
strings (type 11) move it to the top of RAM, above the kernel's 64 MiB
identity map, so the copy goes through temporary read-only mappings. Each
boot must log a valid table with an end-of-table marker and still complete.

usage: hwinfo_smbios_test.py ISO
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

LINE = re.compile(r"SMBIOS: (\d+)\.(\d+) \(BIOS, F0000-FFFFF scan, entry 0x([0-9a-f]+)\), "
                  r"table 0x([0-9a-f]+) (\d+) bytes, (\d+) structures(, no end-of-table)?")

OEM = [arg for _ in range(16) for arg in ("-smbios", "type=11,value=" + "K" * 250)]
CASES = (
    # entry point type, RAM MiB, vCPUs, extra QEMU args
    ("32", 128, 1, []),
    ("64", 128, 1, []),
    ("32", 1024, 4, []),
    ("64", 1024, 4, OEM),
    ("32", 1024, 1, OEM),
)


def boot(iso: Path, eps: str, mem: int, cpus: int, extra) -> str:
    with tempfile.TemporaryDirectory(prefix="kos-smbios-") as directory:
        serial = Path(directory) / "serial.log"
        cmd = ["qemu-system-i386", "-accel", "tcg", "-machine", f"pc,smbios-entry-point-type={eps}",
               "-m", str(mem), "-smp", str(cpus), "-boot", "d", "-cdrom", str(iso),
               "-display", "none", "-monitor", "none", "-serial", f"file:{serial}",
               "-nic", "none", "-no-reboot", *extra]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as vm:
            try:
                deadline = time.monotonic() + 120
                log = ""
                while time.monotonic() < deadline and vm.poll() is None:
                    log = serial.read_text(errors="replace") if serial.exists() else ""
                    if "BOOT STAGE: Complete" in log or "[panic]" in log:
                        break
                    time.sleep(0.5)
                return log
            finally:
                vm.kill()
                vm.wait()


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    iso = Path(sys.argv[1]).resolve(strict=True)
    for eps, mem, cpus, extra in CASES:
        log = boot(iso, eps, mem, cpus, extra)
        found = LINE.search(log)
        label = f"_SM{'3' if eps == '64' else ''}_ entry, {mem} MiB, {cpus} vCPU{', 4 KiB OEM strings' if extra else ''}"
        if not found or "BOOT STAGE: Complete" not in log:
            other = re.search(r"SMBIOS: [^\n]*", log)
            print(f"SMBIOS {label}: FAIL ({other.group(0) if other else 'no SMBIOS line'}"
                  f"{'' if 'BOOT STAGE: Complete' in log else ', boot did not complete'})")
            return 1
        major, length, structures = int(found[1]), int(found[5]), int(found[6])
        table = int(found[4], 16)
        if (eps == "64") != (major >= 3) or found[7] or not structures or not length:
            print(f"SMBIOS {label}: FAIL ({found[0]})")
            return 1
        if extra and (table < 64 << 20 or length < 4000):
            print(f"SMBIOS {label}: FAIL (expected a table above 64 MiB: {found[0]})")
            return 1
        print(f"SMBIOS {label}: PASS ({found[0][8:]}; table {'above' if table >= 64 << 20 else 'below'} 64 MiB)")
    print("SMBIOS discovery in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
