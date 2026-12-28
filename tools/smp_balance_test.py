#!/usr/bin/env python3
"""Bursts, blocking and wake-ups of free kernel threads (#323).

Boots an ISO built with -DKOS_SMP_BALANCE_TEST=ON with 1 and 4 vCPUs (or
KOS_QEMU_CPUS), reads the probe's lines (tools/tests/smp_balance_probe.hpp)
from the serial port and checks them:

  - lost = 0: no thread ran on two CPUs at once
  - stuck = 0: every thread ended, none left blocked or forgotten
  - min > 0, and in burst and steady min >= max / 4: no thread starved
  - with more than one CPU, every CPU made progress in burst and steady
  - migrations per thread and second at most MAX_MIGRATIONS

Usage: smp_balance_test.py ISO [--runs N] [--json FILE]
Prints the probe lines (the trace) and one PASS line per run.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

MAX_MIGRATIONS = {"burst": 4.0, "ring": 25.0, "steady": 2.0}
LINE = re.compile(r"smp-balance: phase=(\w+) (.*)")


def boot(iso, cpus):
    with tempfile.TemporaryDirectory(prefix="kos-smp-balance-") as d:
        serial = Path(d) / "serial.log"
        cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "128", "-smp", str(cpus),
               "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
               "-serial", f"file:{serial}", "-nic", "none", "-no-reboot"]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as vm:
            try:
                deadline, log = time.monotonic() + 150, ""
                while time.monotonic() < deadline and vm.poll() is None:
                    log = serial.read_text(errors="replace") if serial.exists() else ""
                    if "smp-balance: done" in log or "[panic]" in log or "KASSERT" in log:
                        break
                    time.sleep(0.5)
            finally:
                vm.kill()
        return log


def parse(log):
    phases = {}
    for m in LINE.finditer(log):
        f = dict(w.split("=", 1) for w in m[2].split())
        f["per_cpu"] = [int(x) for x in f["per_cpu"].split("/")]
        for k in list(f):
            if k != "per_cpu":
                f[k] = int(f[k])
        phases[m[1]] = f
    return phases


def check(phases, cpus):
    failures = []
    for name in ("burst", "ring", "steady"):
        p = phases.get(name)
        if not p:
            failures.append(f"{name}: no result")
            continue
        if p["cpus"] != cpus:
            failures.append(f"{name}: {p['cpus']} CPUs online, expected {cpus}")
        if p["lost"]:
            failures.append(f"{name}: {p['lost']} units lost (a thread ran on two CPUs at once)")
        if p["stuck"]:
            failures.append(f"{name}: {p['stuck']} threads did not end")
        if p["min"] == 0:
            failures.append(f"{name}: a thread made no progress")
        if name != "ring" and p["min"] * 4 < p["max"]:
            failures.append(f"{name}: starvation, min {p['min']} vs max {p['max']}")
        if cpus > 1 and name != "ring" and min(p["per_cpu"]) == 0:
            failures.append(f"{name}: a CPU made no progress {p['per_cpu']}")
        rate = p["migrations"] / p["workers"] / max(p["seconds"], 1)
        p["migrations_per_thread_s"] = round(rate, 2)
        if rate > MAX_MIGRATIONS[name]:
            failures.append(f"{name}: {rate:.2f} migrations per thread and second (max {MAX_MIGRATIONS[name]})")
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--json", type=Path)
    args = ap.parse_args()
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 4]
    results, failed = [], False
    for cpus in counts:
        for run in range(args.runs):
            log = boot(args.iso.resolve(strict=True), cpus)
            for line in log.splitlines():
                if line.startswith("smp-balance: phase="):
                    print(line, flush=True)
            phases = parse(log)
            failures = check(phases, cpus) if "smp-balance: done" in log else ["the probe did not finish"]
            results.append({"cpus": cpus, "run": run, "phases": phases, "failures": failures})
            for f in failures:
                print(f"SMP balance FAILED ({cpus} vCPU, run {run + 1}): {f}", flush=True)
            if not failures:
                print(f"SMP balance: PASS ({cpus} vCPU, run {run + 1})", flush=True)
            failed = failed or bool(failures)
    if args.json:
        args.json.write_text(json.dumps(results, indent=2) + "\n")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
