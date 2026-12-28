#!/usr/bin/env python3
"""Measure how work spreads over the CPUs (#320, #322).

Boots KOs in text mode with 1, 2 and 4 vCPUs (or KOS_QEMU_CPUS) and reads
`cpustat sched` (scheduler counters per CPU, kos/sched_stats.h) around each
window:

  idle      nothing started: the system's own threads
  cpuload   one independent Ring 3 process per CPU for LOAD seconds, each
            placed at start on the least loaded CPU (#322)
  smpbench  the Ring 3 prime benchmark: one worker per CPU
  kcc-user  a C compile: one ordinary /bin program, as every program starts
  program   one CPU-bound program for LOAD seconds, started the same way

A phase shorter than a few seconds is measured over the recorder's readings
around it (one a second): up to a second more on each side.

For every window and CPU it compares the tick view (busy/idle ticks, what
top and cpustat show) with the halted time the idle loop measures with the
TSC, and reports runs, migrations, ready threads, threads stranded while
the CPU idles, wake-ups and IPIs. A census of threads by affinity comes
with every reading.

With --check (#322's acceptance): in the cpuload windows every online CPU
is busy (measured) at least CHECK_BUSY %, and no CPU's count of pinned
kernel threads changes from the first reading to the last.

Usage: smp_baseline.py ISO SEED [--out DIR] [--check]
Writes DIR/smp-baseline.json and DIR/smp-baseline.md.
"""
import argparse
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from context_menu_test import wait
from shell_scrollback_test import FG, glyph_text_origin, run

IDLE_S = 10
# One CPU-bound program, started as every /bin program is (run-kcc-user)
SPIN_SOURCE = r"""#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main(int argc, char** argv) {
    unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 10, x = 1;
    unsigned t0 = clock();
    while (clock() - t0 < seconds * 1000u)
        for (int i = 0; i < 100000; i++) x = x * 1664525u + 1013904223u;
    printf("spin done %u\n", x & 1u);
    return 0;
}
"""
LOAD_S = 10
CHECK_BUSY = 70
RUNNING = ("idle", "pinned-kernel", "pinned-program", "free-kernel", "free-program")


def fields(line):
    return {k: v for k, v in (w.split("=", 1) for w in line.split() if "=" in w)}


def parse_reading(lines):
    head = [fields(l) for l in lines if l.startswith("cpustat-sched: ")]
    cores = [fields(l) for l in lines if l.startswith("cpustat-sched-core: ")]
    if not head:
        return None
    h = head[-1]
    detected = int(h["detected"])
    if len(cores) < detected:
        return None
    reading = {k: (v if k == "running" else int(v)) for k, v in h.items()}
    reading["cores"] = []
    for c in cores[-detected:]:
        reading["cores"].append({k: (v if k in ("state", "running") else int(v)) for k, v in c.items()})
    return reading


def window(name, a, b, seconds):
    """Differences between two readings, per CPU"""
    dtsc = b["tsc"] - a["tsc"]
    rows = []
    for ca, cb in zip(a["cores"], b["cores"]):
        if cb["state"] != "online":
            rows.append({"cpu": cb["cpu"], "state": cb["state"]})
            continue
        d = {k: cb[k] - ca[k] for k in cb if isinstance(cb[k], int) and k != "cpu"}
        ticks = d["busy"] + d["idle"]
        samples = max(d["samples"], 1)
        rows.append({
            "cpu": cb["cpu"], "state": "online",
            "tick_busy_pct": round(100 * d["busy"] / ticks, 1) if ticks else None,
            "halted_pct": round(100 * d["halted"] / dtsc, 1) if dtsc else None,
            "measured_busy_pct": round(100 - 100 * d["halted"] / dtsc, 1) if dtsc else None,
            "runs_s": round(d["runs"] / seconds, 1),
            "switches_s": round(d["switches"] / seconds, 1),
            "migrations_in": d["migrations_in"],
            "ready_eligible_avg": round(d["eligible"] / samples, 2),
            "ready_pinned_avg": round(d["ready_pinned"] / samples, 2),
            "stranded_per_idle_tick": round(d["stranded"] / d["idle"], 2) if d["idle"] else 0.0,
            "wake_local": d["wake_local"], "wake_remote": d["wake_remote"],
            "ipi_sent": d["ipi_sent"], "ipi_received": d["ipi_received"],
            "affinity_moves": d["affinity_moves"], "handovers": d["handovers"],
            "placed": d.get("placed", 0),
            "pinned_kernel": cb["pinned_kernel"], "pinned_program": cb["pinned_program"],
            "running": cb["running"],
        })
    return {"window": name, "seconds": round(seconds, 1), "ticks": b["tick"] - a["tick"],
            "threads": b["threads"], "free_kernel": b["free_kernel"], "free_program": b["free_program"],
            "cpus": rows}


class Baseline:
    def __init__(self, cpus, out, graphical=False):
        self.cpus = cpus
        self.out = out
        self.graphical = graphical
        self.windows = []

    def prepare(self, disk, work):
        import subprocess
        self.serial = work / "serial.log"
        self.vga = work / "cells.bin"
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)
        # kcc-user compiles inside the user's own folder
        source = work / "cubo.c"
        source.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/home/examples/cubo.c"]))
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(source), "::/home/users/0/cubo.c"], check=True)
        spin = work / "spin.c"
        spin.write_text(SPIN_SOURCE)
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(spin), "::/home/users/0/spin.c"], check=True)

    def qemu_args(self, _work):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            raw = self.vga.read_bytes()[::2]
            return "\n".join(raw[i:i + 80].decode("ascii", "replace").rstrip() for i in range(0, len(raw), 80))

        def prompt():
            text = screen().rstrip()
            return bool(text) and text.splitlines()[-1].startswith("root@kos:") and text.endswith("#")

        # The kernel's recorder (`cpustat record`) writes the counters to the
        # serial port once a second, without the shell: a background thread
        # timestamps each complete reading as it arrives.
        readings, stop = [], threading.Event()

        def follow():
            done, pending = 0, []
            while not stop.is_set():
                data = self.serial.read_bytes().decode("utf-8", "replace").split("\n")[:-1]
                for line in data[done:]:
                    line = line.rstrip("\r")
                    if line.startswith("cpustat-sched: "):
                        pending = [line]
                    elif line.startswith("cpustat-sched-core: ") and pending:
                        pending.append(line)
                        r = parse_reading(pending)
                        if r and len(pending) == 1 + r["detected"]:
                            r["at"] = time.monotonic()
                            readings.append(r)
                            pending = []
                done = len(data)
                time.sleep(0.05)
        watcher = threading.Thread(target=follow, daemon=True)

        def command(line, marker=None, seconds=60):
            type_text("clear"); key("ret")
            wait(prompt, "fresh prompt", 20)
            type_text(line); key("ret")
            start = time.monotonic()
            if marker:
                try:
                    wait(lambda: marker in screen(), f"{line}: {marker}", seconds)
                except RuntimeError as err:
                    raise RuntimeError(screen()) from err
            return start, time.monotonic()

        def phase(name, start, end):
            # Readings from the first after the start to the last before the end
            wait(lambda: readings[-1]["at"] > end + 0.3, f"{name}: a reading after it", 10)
            inside = [r for r in readings if start <= r["at"] <= end + 0.3]
            if len(inside) >= 3:
                a, b = inside[0], inside[-1]
            else:   # a short phase: the readings around it (up to a second more on each side)
                a = [r for r in readings if r["at"] <= start][-1]
                b = [r for r in readings if r["at"] > end][0]
            seconds = (b["tick"] - a["tick"]) / 100
            self.windows.append(window(name, a, b, seconds))
            print(json.dumps(self.windows[-1]), flush=True)

        if self.graphical:
            # The desktop with a terminal (autostarted by run()): the same
            # recorder, typed into it; cpuload's start is on the serial port.
            wait(lambda: glyph_text_origin(shot(), "@kos:", FG), "desktop terminal prompt", 180)
            time.sleep(5)
            watcher.start()
            type_text("cpustat record 900"); key("ret")
            wait(lambda: len(readings) >= 2, "the recorder's first readings", 30)
            start = time.monotonic(); time.sleep(IDLE_S); phase("desktop idle", start, time.monotonic())
            offset = len(self.serial.read_bytes())
            type_text(f"cpuload {self.cpus} {LOAD_S} fg"); key("ret")
            wait(lambda: b"foreground threads" in self.serial.read_bytes()[offset:], "cpuload started", 30)
            start = time.monotonic()
            time.sleep(LOAD_S - 1); phase("desktop cpuload", start, start + LOAD_S - 1)
            stop.set()
            self.take_census(readings)
            return
        wait(prompt, "root prompt", 120)
        time.sleep(5)    # let the boot settle (services, first telemetry samples)
        watcher.start()
        command("cpustat record 900", "cpustat-stream: 900 s")
        wait(lambda: len(readings) >= 2, "the recorder's first readings", 20)
        start = time.monotonic(); time.sleep(IDLE_S); phase("idle", start, time.monotonic())
        start, _ = command(f"cpuload {self.cpus} {LOAD_S} fg", f"cpuload: {self.cpus} foreground threads")
        time.sleep(LOAD_S - 0.5); phase("cpuload", start, start + LOAD_S - 0.5)
        time.sleep(2)
        phase("smpbench", *command("smpbench 1000000", "smpbench (Ring 3)", 240))
        command("cd /home/users/0")
        phase("kcc-user", *command("kcc-user --project -o cubo.uelf ./cubo.c", "cubo.uelf (", 240))
        command("kcc-user --project -o spin.uelf ./spin.c", "spin.uelf (", 240)
        phase("program", *command(f"run-kcc-user /home/users/0/spin.uelf {LOAD_S}", "spin done", 120))
        command("cpustat record 0")
        stop.set()
        self.take_census(readings)

    def take_census(self, readings):
        def pinned(r):
            return [(c["pinned_kernel"], c["pinned_program"]) for c in r["cores"] if c["state"] == "online"]
        last = readings[-1]
        self.census = {"threads": last["threads"], "free_kernel": last["free_kernel"],
                       "free_program": last["free_program"], "pinned": pinned(last),
                       "pinned_first": pinned(readings[0])}


def markdown(results):
    out = []
    for name, data in results.items():
        out.append(f"### {name}\n")
        c = data["census"]
        pinned = ", ".join(f"CPU {i}: {k} kernel + {p} program" for i, (k, p) in enumerate(c["pinned"]))
        out.append(f"Threads after the run: {c['threads']} live; free (any CPU): {c['free_kernel']} kernel, "
                   f"{c['free_program']} program; pinned: {pinned}.\n")
        out.append("| Window | CPU | Busy, ticks | Busy, measured (TSC) | Runs/s | Migrations in | "
                   "Ready eligible | Stranded / idle tick | Wakes local/remote | IPIs sent/received | Placed |")
        out.append("| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |")
        for w in data["windows"]:
            for r in w["cpus"]:
                if r["state"] != "online":
                    out.append(f"| {w['window']} | {r['cpu']} | {r['state']} | | | | | | | | |")
                    continue
                out.append(f"| {w['window']} ({w['seconds']} s) | {r['cpu']} | {r['tick_busy_pct']} % | "
                           f"{r['measured_busy_pct']} % | {r['runs_s']} | {r['migrations_in']} | "
                           f"{r['ready_eligible_avg']} | {r['stranded_per_idle_tick']} | "
                           f"{r['wake_local']}/{r['wake_remote']} | {r['ipi_sent']}/{r['ipi_received']} | "
                           f"{r['placed']} |")
        out.append("")
    return "\n".join(out)


def check(results):
    """#322's acceptance; returns the failures"""
    failures = []
    for name, data in results.items():
        c = data["census"]
        kernel_first = [k for k, _ in c["pinned_first"]]
        kernel_last = [k for k, _ in c["pinned"]]
        if kernel_first != kernel_last:
            failures.append(f"{name}: pinned kernel threads per CPU changed {kernel_first} -> {kernel_last}")
        for w in data["windows"]:
            if not w["window"].endswith("cpuload"):
                continue
            for r in w["cpus"]:
                if r["state"] == "online" and (r["measured_busy_pct"] or 0) < CHECK_BUSY:
                    failures.append(f"{name}, {w['window']}: CPU {r['cpu']} busy {r['measured_busy_pct']} %")
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    ap.add_argument("--out", type=Path, default=Path("smp-baseline"))
    ap.add_argument("--check", action="store_true", help="fail unless #322's acceptance holds")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 2, 4]
    results = {}
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        for graphical in (False, True):
            scenario = Baseline(cpus, args.out, graphical)
            with tempfile.TemporaryDirectory(prefix="kos-smp-baseline-") as work:
                run(args.iso.resolve(strict=True), args.disk.resolve(strict=True), graphical, Path(work),
                    scenario=scenario)
            key = f"{cpus} vCPU, {'desktop' if graphical else 'text mode'}"
            results[key] = {"windows": scenario.windows, "census": scenario.census}
            print(f"SMP baseline: {key} measured", flush=True)
    (args.out / "smp-baseline.json").write_text(json.dumps(results, indent=2) + "\n")
    (args.out / "smp-baseline.md").write_text(markdown(results) + "\n")
    print(markdown(results))
    if args.check:
        failures = check(results)
        for f in failures:
            print("SMP placement check FAILED: " + f, flush=True)
        if failures:
            sys.exit(1)
        print("SMP placement check: PASS", flush=True)


if __name__ == "__main__":
    main()
