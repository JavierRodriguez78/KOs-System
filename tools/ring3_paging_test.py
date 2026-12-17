#!/usr/bin/env python3
"""Run the paging probe in a dedicated BIOS VM with no writable disks."""
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def run(iso: Path, cpus: int) -> None:
    with tempfile.TemporaryDirectory(prefix="kos-ring3-") as directory:
        serial = Path(directory) / "serial.log"
        cmd = [
            "qemu-system-i386", "-accel", "tcg", "-m", "128", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-nic", "none", "-no-reboot",
        ]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as vm:
            try:
                deadline = time.monotonic() + 85
                log = ""
                while time.monotonic() < deadline:
                    if serial.exists():
                        log = serial.read_text(errors="replace")
                    if "ring3-paging: FAIL" in log or vm.poll() is not None:
                        break
                    smp_online = cpus == 1 or f"SMP: {cpus} of {cpus} CPUs online" in log
                    if (smp_online and "ring3-paging: PASS" in log
                            and "Multitasking environment started" in log):
                        print(f"ring3-paging: PASS ({cpus} vCPU, kernel reached multitasking)")
                        return
                    time.sleep(0.25)
                print(log[-12000:], file=sys.stderr)
                if vm.poll() is not None and vm.stderr:
                    print(vm.stderr.read().decode(errors="replace"), file=sys.stderr)
                raise SystemExit(f"ring3-paging: failed with {cpus} vCPU")
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    try:
                        vm.wait(timeout=5)
                    except subprocess.TimeoutExpired:
                        vm.kill()
                        vm.wait()


if __name__ == "__main__":
    if len(sys.argv) != 2 or not (iso := Path(sys.argv[1]).resolve()).is_file():
        raise SystemExit("usage: ring3_paging_test.py <paging-test.iso>")
    for cpus in (1, 4):
        run(iso, cpus)
