#!/usr/bin/env python3
"""Run Ring 3 probes in a dedicated BIOS VM; optional disk uses a temporary overlay."""
import os
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def run(iso: Path, cpus: int, mode: str, seed=None) -> None:
    with tempfile.TemporaryDirectory(prefix="kos-ring3-") as directory:
        serial = Path(directory) / "serial.log"
        cmd = [
            "qemu-system-i386", "-accel", "tcg", "-m", "128", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-nic", "none", "-no-reboot",
        ]
        if seed:
            cmd += ["-drive", f"file={seed},format=raw,if=ide,snapshot=on"]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as vm:
            try:
                deadline = time.monotonic() + (180 if mode == "--migrate" else 85)
                log = ""
                while time.monotonic() < deadline:
                    if serial.exists():
                        log = serial.read_text(errors="replace")
                    if "ring3-paging: FAIL" in log or "[panic]" in log or vm.poll() is not None:
                        break
                    smp_online = cpus == 1 or f"SMP: {cpus} of {cpus} CPUs online" in log
                    if mode == "--proc":
                        probe = ("ring3-process: two terminals + monitor cancellation + wait PASS" in log
                                 and "ring3-io: handle ownership + reuse + cleanup + isolated input PASS" in log
                                 and "ring3-admin: narrow grant, default deny and cancellation PASS" in log
                                 and "ring3-monitor: scoped snapshot and bounded sleep PASS" in log
                                 and "ring3-process-bin: ps/threads UID isolation PASS" in log
                                 and "ring3-process-control: owner/root, suspend/resume, stale ID and cleanup PASS" in log
                                 and "ring3-sleep-yield: blocked wait, elapsed ticks, yield and reap PASS" in log)
                        if os.environ.get("KOS_REQUIRE_SMP_PROBES") == "1":
                            probe = probe and all(marker in log for marker in (
                                "ring3-paging: PASS",
                                "ring3-smp: pinned tasks + LAPIC/x87 + reuse + exits PASS",
                            )) and all(f"ring3-tss: CPU {i:02} PASS" in log for i in range(cpus))
                    elif mode == "--smp":
                        probe = all(marker in log for marker in (
                            "ring3-smp: pinned tasks + LAPIC/x87 + reuse + exits PASS",
                            "boot-mmio: sealed before SMP; runtime admission denied PASS",
                            "mmio-tlb: bounded range + all online CPU epoch acknowledgments PASS",
                            "runtime-mmio: real shared PTE + private alias exclusion + bounded pins + revoke PASS",
                            "runtime-mmio: ECAM full-extent conflict denied PASS",
                        )) and (cpus == 1 or all(marker in log for marker in (
                            "mmio-tlb: missing remote ack timeout + permanent refusal PASS",
                            "runtime-mmio: lost ack keeps resource quarantined + no new pins or aliases PASS",
                        )))
                    elif mode == "--migrate":
                        probe = "ring3-migrate: moves at user boundaries + x87 + uaccess + kills + reuse PASS" in log
                        if probe:
                            print(next(l for l in log.splitlines() if l.startswith("ring3-migrate: cpus=")))
                    elif mode == "--elf":
                        probe = "ring3-elf: linked ELF32 + argv + BSS + guard + rollback PASS" in log
                    elif mode == "--syscall":
                        probe = "ring3-syscall: version + errors + copy + yield PASS" in log
                        if os.environ.get("KOS_REQUIRE_ABI_PROBES") == "1":
                            probe = probe and all(marker in log for marker in (
                                "ring3-context: CPL3 + PIT + context + x87 PASS",
                                "ring3-fault: 3 synthetic faults + peer + cleanup PASS",
                                "ring3-uaccess: bounds + pages + ownership + strings PASS",
                                "ring3-elf: linked ELF32 + argv + BSS + guard + rollback PASS",
                            ))
                    elif mode == "--uaccess":
                        probe = "ring3-uaccess: bounds + pages + ownership + strings PASS" in log
                    elif mode == "--fault":
                        probe = "ring3-fault: 3 synthetic faults + peer + cleanup PASS" in log
                    elif mode == "--context":
                        probe = "ring3-context: CPL3 + PIT + context + x87 PASS" in log
                    elif mode == "--tss":
                        probe = all(f"ring3-tss: CPU {i:02} PASS" in log for i in range(cpus))
                    else:
                        probe = "ring3-paging: PASS" in log and "boot-mmio: real PTE, exclusivity, stale token, revoke PASS" in log and "boot-mmio: ECAM full-extent conflict denied PASS" in log
                    if smp_online and probe and "BOOT STAGE: Complete" in log:
                        kind = f"ring3-{mode[2:]}" if mode else "ring3-paging"
                        print(f"{kind}: PASS ({cpus} vCPU, completed boot)")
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
    modes = ("", "--tss", "--context", "--fault", "--uaccess", "--syscall", "--elf", "--smp", "--migrate", "--proc")
    mode = sys.argv[2] if len(sys.argv) >= 3 else ""
    if (mode not in modes or len(sys.argv) not in ((4,) if mode == "--proc" else (2, 3))
            or not (iso := Path(sys.argv[1]).resolve()).is_file()):
        raise SystemExit("usage: ring3_paging_test.py <test.iso> [--tss|--context|--fault|--uaccess|--syscall|--elf|--smp|--migrate|--proc <seed.img>]")
    seed = Path(sys.argv[3]).resolve(strict=True) if mode == "--proc" else None
    single = mode in ("--context", "--fault", "--uaccess", "--syscall", "--elf")
    matrix = (int(os.environ["KOS_QEMU_CPUS"]),) if "KOS_QEMU_CPUS" in os.environ else (1, 4)
    for cpus in ((1,) if single else matrix):
        run(iso, cpus, mode, seed)
