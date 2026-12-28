#!/usr/bin/env python3
"""The SMP regression matrix's kernel threads (#323, #326).

Boots an ISO built with -DKOS_SMP_BALANCE_TEST=ON with 1, 2 and 4 vCPUs (or
KOS_QEMU_CPUS), reads the probe's lines (tools/tests/smp_balance_probe.hpp)
from the serial port and checks them against thresholds fixed before any
measurement (#326; kernel/docs/smp.md#regression-matrix):

  every phase  lost = 0: no thread ran on two CPUs at once; stuck = 0:
               every thread ended; min > 0: every thread made progress
  burst, steady, pinned, latency
               min >= max / 4 (no thread starved); with more than one CPU,
               every CPU made progress
  pinned       strays = 0: a pinned thread never ran on another CPU
  priority     high >= PRIORITY_RATIO x normal, normal_min > 0 (lower
               priorities still run), high_min >= high_max / 4
  latency      at least MIN_SAMPLES wake-ups and max <= LATENCY_MAX_US from
               UnblockTask to the thread running: no wake-up waited for a
               tick. The p95 is bounded over several runs by
               tools/smp_matrix.py: under QEMU TCG one run's p95 follows the
               host's scheduling of the vCPU threads (0.1-3 ms, #326)
  exit         left = 0 (no probe thread alive) and CPUs other than 0 idle
               at least EXIT_IDLE % of the next second
  migrations per thread and second at most MAX_MIGRATIONS; in the ring, per
  pass of the token at most RING_MIGRATIONS_PER_PASS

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

PHASES = ("burst", "ring", "steady", "pinned", "priority", "latency")
MAX_MIGRATIONS = {"burst": 4.0, "steady": 2.0, "pinned": 4.0, "priority": 10.0, "latency": 4.0}
# The ring's rate follows how fast the token goes round, which depends on
# the number of threads: bounded per pass instead (#326)
RING_MIGRATIONS_PER_PASS = 0.10
SHARED = ("burst", "steady", "pinned", "latency")     # the work is shared: no thread starves
PRIORITY_RATIO = 4
MIN_SAMPLES = 100
LATENCY_MAX_US = 20000
EXIT_IDLE = 90
LINE = re.compile(r"smp-balance: phase=(\w+) (.*)")
EXIT = re.compile(r"smp-balance: exit (.*)")


def boot(iso, cpus):
    with tempfile.TemporaryDirectory(prefix="kos-smp-balance-") as d:
        serial = Path(d) / "serial.log"
        cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "128", "-smp", str(cpus),
               "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
               "-serial", f"file:{serial}", "-nic", "none", "-no-reboot"]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as vm:
            try:
                deadline, log = time.monotonic() + 300, ""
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
    m = EXIT.search(log)
    if m:
        f = dict(w.split("=", 1) for w in m[1].split())
        phases["exit"] = {"cpus": int(f["cpus"]), "left": int(f["left"]),
                          "idle": [int(x) for x in f["idle"].split("/")]}
    return phases


def us(p, key):
    return round(p[key] * 10000 / p["tsc_per_tick"]) if p.get("tsc_per_tick") else None


def check(phases, cpus):
    failures = []
    for name in PHASES:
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
        if name in SHARED and p["min"] * 4 < p["max"]:
            failures.append(f"{name}: starvation, min {p['min']} vs max {p['max']}")
        if cpus > 1 and name in SHARED and min(p["per_cpu"]) == 0:
            failures.append(f"{name}: a CPU made no progress {p['per_cpu']}")
        rate = p["migrations"] / p["workers"] / max(p["seconds"], 1)
        p["migrations_per_thread_s"] = round(rate, 2)
        if name == "ring":
            per_pass = p["migrations"] / max(p["work"], 1)
            p["migrations_per_pass"] = round(per_pass, 3)
            if per_pass > RING_MIGRATIONS_PER_PASS:
                failures.append(f"ring: {per_pass:.3f} migrations per pass (max {RING_MIGRATIONS_PER_PASS})")
        elif rate > MAX_MIGRATIONS[name]:
            failures.append(f"{name}: {rate:.2f} migrations per thread and second (max {MAX_MIGRATIONS[name]})")
        if name == "pinned" and p.get("strays", 1):
            failures.append(f"pinned: {p.get('strays')} units of pinned threads ran on another CPU")
        if name == "priority":
            if p["high"] < PRIORITY_RATIO * p["normal"]:
                failures.append(f"priority: high {p['high']} < {PRIORITY_RATIO} x normal {p['normal']}")
            if p["normal_min"] == 0:
                failures.append("priority: a normal thread starved behind the high ones")
            if p["high_min"] * 4 < p["high_max"]:
                failures.append(f"priority: high threads uneven, min {p['high_min']} vs max {p['high_max']}")
        if name == "latency":
            p["p50_us"], p["p95_us"], p["max_us"] = us(p, "lat_p50"), us(p, "lat_p95"), us(p, "lat_max")
            if p["samples"] < MIN_SAMPLES:
                failures.append(f"latency: {p['samples']} wake-ups (min {MIN_SAMPLES})")
            if p["max_us"] is None or p["max_us"] > LATENCY_MAX_US:
                failures.append(f"latency: max {p['max_us']} us (limit {LATENCY_MAX_US})")
    e = phases.get("exit")
    if not e:
        failures.append("exit: no result")
    else:
        if e["left"]:
            failures.append(f"exit: {e['left']} probe threads still alive")
        if any(i < EXIT_IDLE for i in e["idle"][1:]):
            failures.append(f"exit: CPUs not back to idle {e['idle']} (min {EXIT_IDLE} % on CPUs 1..)")
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--json", type=Path)
    args = ap.parse_args()
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 2, 4]
    results, failed = [], False
    for cpus in counts:
        for run in range(args.runs):
            log = boot(args.iso.resolve(strict=True), cpus)
            for line in log.splitlines():
                if line.startswith(("smp-balance: phase=", "smp-balance: exit")):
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
