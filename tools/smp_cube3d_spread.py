#!/usr/bin/env python3
"""Two software cube3d windows at once on the desktop: where do they run?

Boots the desktop, starts the kernel's recorder (`cpustat record`), runs
`cube3d --software --bench` in two terminal tabs at the same time and
prints, per CPU, the busy share over the window both ran in, plus each
cube's frame rate. Before the CPU 0 syscall bounce every /bin program was
pinned to CPU 0, so both cubes shared it while the other CPUs idled.

usage: smp_cube3d_spread.py ISO DISK [--check]
  KOS_QEMU_CPUS=N for one count (default 1 and 4).
  --check: with more than one CPU, fail unless the cubes' work leaves
  CPU 0 (runs on the other CPUs at least as often as frames).
"""
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import FG, glyph_text_origin, run
from ring3_net_gui_tabs import ProgressTabs, TAB_WIDTH
from smp_baseline import parse_reading, window

BENCH_S = 20
SIZE = os.environ.get("KOS_CUBE_SIZE", "320 240")


class Tabs(ProgressTabs):
    """ProgressTabs with any tab index (clicking past the last opens one)."""
    def select(self, index, prompt=False):
        width, height, _ = self.shot()
        x = self.x + (15 if index == 0 else index * TAB_WIDTH + 10)
        y = self.y - 10
        for events in ([{"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (width - 1))}},
                        {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (height - 1))}}],):
            self.qmp("input-send-event", events=events)
        time.sleep(0.15)
        for down in (True, False):
            self.qmp("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
            time.sleep(0.18)
        self.qmp("input-send-event", events=[{"type": "abs", "data": {"axis": "x", "value": 0}},
                                             {"type": "abs", "data": {"axis": "y", "value": 0}}])
        self.wait_active(index, prompt=prompt)


class Spread:
    persist_scratch = True
    def __init__(self, cpus):
        self.cpus = cpus
        self.result = None

    def prepare(self, disk, work):
        self.disk, self.serial = disk, work / "serial.log"
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)

    def qemu_args(self, _work):
        return []

    def read_log(self, name):
        out = subprocess.run(["mtype", "-i", str(self.disk), "::/home/users/0/" + name],
                             capture_output=True, text=True)
        line = out.stdout
        if out.returncode or not line.endswith("\n") or "lost=" not in line:
            return None
        fields = line.split(" device=")[0].split()[1:]
        return dict(w.split("=", 1) for w in fields)

    def exercise(self, shot, qmp, type_text, key):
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

        wait(lambda: glyph_text_origin(shot(), "@kos:", FG), "desktop terminal prompt", 180)
        time.sleep(5)
        # The recorder keeps its terminal: one tab for it, one per cube
        tabs = Tabs(shot, qmp, type_text, key)
        tabs.select(1, prompt=True)
        tabs.select(2, prompt=True)
        tabs.select(0, prompt=True)
        threading.Thread(target=follow, daemon=True).start()
        tabs.command("cpustat record 900")
        wait(lambda: len(readings) >= 2, "the recorder's first readings", 30)
        bench = f"--software --bench {BENCH_S} --log /home/users/0/"
        tabs.select(1, prompt=True)
        tabs.command(f"cube3d {SIZE} {bench}cubea.txt")
        time.sleep(1.5)
        tabs.select(2, prompt=True)
        tabs.command(f"cube3d {SIZE} {bench}cubeb.txt")
        # cube3d warms up for 2 s, then benches BENCH_S: measure the middle
        start = time.monotonic() + 4
        time.sleep(4 + BENCH_S - 6)
        end = time.monotonic()
        wait(lambda: readings[-1]["at"] > end + 0.3, "a reading after the window", 10)
        inside = [r for r in readings if start <= r["at"] <= end + 0.3]
        assert len(inside) >= 3, len(inside)
        a, b = inside[0], inside[-1]
        win = window("two cube3d --software", a, b, (b["tick"] - a["tick"]) / 100)
        try:
            cubes = [wait(lambda n=n: self.read_log(n), f"{n} written", 90) for n in ("cubea.txt", "cubeb.txt")]
        except RuntimeError:
            print("logs:", self.read_log("cubea.txt"), self.read_log("cubeb.txt"), flush=True)
            for tab in (2, 1):
                tabs.select(tab)
                w, h, rgb = shot()
                Path(os.environ.get("KOS_SHOT", "/tmp/kos-cube3d-spread") + f"{tab}.ppm").write_bytes(
                    b"P6 %d %d 255\n" % (w, h) + rgb)
            raise
        stop.set()
        self.result = {"window": win, "cubes": cubes}
        print(json.dumps(self.result), flush=True)


def table(cpus, result):
    lines = [f"{cpus} vCPU: " + " | ".join(
        f"CPU{c['cpu']} {c.get('tick_busy_pct', '-')}% busy, {c.get('runs_s', 0)} runs/s"
        for c in result["window"]["cpus"])]
    for i, cube in enumerate(result["cubes"]):
        lines.append(f"  cube {i}: {cube['count']} frames in {cube['ms']} ms, "
                     f"{int(cube['count']) * 1000 // max(int(cube['ms']), 1)} fps, render {cube['render_us']} us")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 4]
    failures = []
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        scenario = Spread(cpus)
        with tempfile.TemporaryDirectory(prefix="kos-cube3d-spread-") as work:
            run(args.iso.resolve(strict=True), args.disk.resolve(strict=True), True, Path(work),
                scenario=scenario)
        print(table(cpus, scenario.result), flush=True)
        if cpus > 1:
            # The cubes run elsewhere at least once per frame of each (a
            # present moves one to CPU 0, the next preemption may move it out)
            runs = sum(c.get("runs_s", 0) for c in scenario.result["window"]["cpus"][1:])
            fps = sum(int(c["count"]) * 1000 // max(int(c["ms"]), 1) for c in scenario.result["cubes"])
            if runs < fps:
                failures.append(f"{cpus} vCPU: the cubes stayed on CPU 0 ({runs} runs/s elsewhere, {fps} fps)")
    for f in failures:
        print("cube3d spread check FAILED: " + f, flush=True)
    if args.check and failures:
        sys.exit(1)
    if args.check:
        print("cube3d spread check: PASS", flush=True)


if __name__ == "__main__":
    main()
