#!/usr/bin/env python3
"""Data for the adaptive CPU model (#81, #279, kernel/docs/cpu_training.md).

Each scenario boots KOs in QEMU, starts a program that draws as fast as it
can and a fixed load, and sweeps the background quota from 100% to 20% and
back (`cpuquota sweep`). Every telemetry sample goes to one JSON file per
run. Scenarios run one at a time: nothing else should use the computer.

usage: cpu_model_collect.py ISO SEED OUT_DIR [--game FILE] [--uelf NAME=FILE ...]
                            [--only NAME ...] [--runs N] [--first-run N]

FILE is the game ceniza compiled with kcc (kernel/docs/ceniza.md); the
evaluation scenarios need it. --uelf adds the other programs compiled with
kcc: cubo (validation) and ventana (evaluation), from /home/examples. The
disk image is copied, never changed.
"""
import argparse
import json
import os
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_telemetry_test as T

DWELL_S = 6                              # per quota level; the control needs over 5 s
LEVELS = 33                              # 100% to 20% and back, in steps of 5
# name: (set, CPUs, background threads, foreground threads, program). Whole
# scenarios are for one set only. Training chooses the weights, validation
# chooses among sizes and seeds (#279), and evaluation is only reported. The
# evaluation has two programs that no other set uses, the game ceniza and the
# light ventana, which waits 16 ms between frames, and mixes of CPUs and loads
# that the training does not have; validation has the kcc cube cubo, which the
# training does not use either.
CUBE, SMALL = "cube3d 320 240 --software", "cube3d 128 96 --software"
GAME, LIGHT, CUBO = ("run-kcc-user /home/users/0/" + n + ".uelf" for n in ("c", "ventana", "cubo"))
SCENARIOS = {
    "cube-1-1": ("train", 1, 1, 0, CUBE),
    "cube-1-4": ("train", 1, 4, 0, CUBE),
    "cube-2-0": ("train", 2, 0, 0, CUBE),
    "cube-2-1": ("train", 2, 1, 0, CUBE),
    "cube-2-2": ("train", 2, 2, 0, CUBE),
    "cube-2-6": ("train", 2, 6, 0, CUBE),
    "cube-2-8": ("train", 2, 8, 0, CUBE),
    "cube-2-4-fg2": ("train", 2, 4, 2, CUBE),
    "cube-4-4": ("train", 4, 4, 0, CUBE),
    "cube-4-12": ("train", 4, 12, 0, CUBE),
    "small-1-2": ("train", 1, 2, 0, SMALL),
    "small-2-4": ("train", 2, 4, 0, SMALL),
    "small-2-8": ("train", 2, 8, 0, SMALL),
    "small-4-2": ("train", 4, 2, 0, SMALL),
    "none-2-2": ("train", 2, 2, 0, None),
    "cubo-1-2": ("val", 1, 2, 0, CUBO),
    "cubo-2-4": ("val", 2, 4, 0, CUBO),
    "cubo-4-6": ("val", 4, 6, 0, CUBO),
    "cube-3-3": ("val", 3, 3, 0, CUBE),
    "none-1-2": ("val", 1, 2, 0, None),
    "game-1-2": ("eval", 1, 2, 0, GAME),
    "game-2-2": ("eval", 2, 2, 0, GAME),
    "game-2-6": ("eval", 2, 6, 0, GAME),
    "game-4-8": ("eval", 4, 8, 0, GAME),
    "light-1-2": ("eval", 1, 2, 0, LIGHT),
    "light-2-6": ("eval", 2, 6, 0, LIGHT),
    "light-4-8": ("eval", 4, 8, 0, LIGHT),
    "cube-2-3-fg1": ("eval", 2, 3, 1, CUBE),
    "cube-3-6": ("eval", 3, 6, 0, CUBE),
    "none-4-4": ("eval", 4, 4, 0, None),
}
# The taskbar's buttons, on a 1280x800 screen: new terminal, and the program
NEW_TERMINAL, PROGRAM_BUTTON = (12, 789), (608, 789)


class Busy(Exception):
    """Other work used the computer while measuring."""


class HostLoad:
    """CPU used by everything on this computer but the given process, in
    cores: other work slows QEMU down and would spoil the frame times."""
    MAX_CORES = 1.0                      # on average

    def __init__(self, pid=None):
        self.pid, self.last = pid, None
        self.read()

    def read(self):
        tick = os.sysconf("SC_CLK_TCK")
        busy = [int(v) for v in Path("/proc/stat").read_text().split("\n", 1)[0].split()[1:9]]
        total = (sum(busy) - busy[3] - busy[4]) / tick
        own = 0.0
        if self.pid:
            fields = Path(f"/proc/{self.pid}/stat").read_text().rsplit(")", 1)[1].split()
            own = (int(fields[11]) + int(fields[12])) / tick
        now = (time.monotonic(), total - own)
        cores = (now[1] - self.last[1]) / max(now[0] - self.last[0], 1e-3) if self.last else 0.0
        self.last = now
        return cores


def wait_until_quiet():
    load, quiet = HostLoad(), 0
    told = False
    while quiet < 3:
        time.sleep(4)
        quiet = quiet + 1 if load.read() < HostLoad.MAX_CORES else 0
        if not quiet and not told:
            print("waiting: something else is using the computer", flush=True)
            told = True


class Desktop(T.Desktop):
    def stats(self, start=0):
        # The last line may still be half written, and a kernel message can
        # land in the middle of any other: those samples are left out
        out = []
        for line in self.stat_lines()[start:]:
            try:
                out += [s for s in T.parse([line]) if "cost_us" in s]
            except ValueError:
                pass
        return out

    def typ(self, text):
        names = {" ": "spc", "-": "minus", "/": "slash", ".": "dot"}
        for ch in text:
            self.key(names.get(ch, ch))
        self.key("ret")


def with_program(seed, name, program, work):
    """A copy of the disk image with a program compiled with kcc in it."""
    image = Path(work) / "seed.img"
    shutil.copyfile(seed, image)
    for folder in ("::/home/users", "::/home/users/0"):
        subprocess.run(["mmd", "-D", "s", "-i", str(image), folder], capture_output=True)
    subprocess.run(["mcopy", "-o", "-i", str(image), str(program), f"::/home/users/0/{name}.uelf"], check=True)
    return image


def collect(iso, seed, name, uelf=None, dwell=DWELL_S):
    """`uelf`: the programs compiled with kcc, by the name they run as."""
    kind, cpus, background, foreground, program = SCENARIOS[name]
    seconds = LEVELS * dwell
    with tempfile.TemporaryDirectory(prefix="kos-cpu-model-") as work, \
            tempfile.TemporaryDirectory(prefix="kos-cpu-model-") as disk:
        if program and program.startswith("run-kcc-user"):
            needed = program.rsplit("/", 1)[1][:-len(".uelf")]
            if needed not in (uelf or {}):
                raise RuntimeError(f"{name} needs " + ("--game" if needed == "c" else f"--uelf {needed}=FILE"))
            seed = with_program(seed, needed, uelf[needed], disk)
        with Desktop(iso, seed, Path(work), cpus) as d:
            def drawing():
                return any(s["frames"] for s in d.stats()[-2:])

            d.command(f"cpustat stream {seconds + 180}", r"cpustat-stream: .*")
            if program:
                # Before the load, which would lose keys. Its terminal waits
                # for it: the other commands go to a new one.
                d.typ(program)
                T.wait(drawing, "the program's frames", 40)
                alone = len(d.stat_lines())
                T.wait(lambda: len(d.stat_lines()) >= alone + 6, "samples without load", 20)
                free = [s for s in d.stats(alone) if s["complete"] and s["frame_us"]]
                shells = d.log().count("Threaded shell created")
                d.click(*NEW_TERMINAL)
                T.wait(lambda: d.log().count("Threaded shell created") > shells, "a new terminal", 20)
            d.command("cpuquota on", r"cpuquota: result=on .*")
            if foreground:
                d.command(f"cpuload {foreground} {seconds + 120} fg", r"cpuload: \d+ foreground .*")
            if background:
                d.command(f"cpuload {background} {seconds + 120}", r"cpuload: \d+ background .*")
            d.command(f"cpuquota sweep {dwell}", r"cpuquota: result=sweep .*")
            if program:
                for left in (2, 1, 0):       # under load a click may be lost
                    d.click(*PROGRAM_BUTTON)
                    try:
                        T.wait(drawing, "the program in front again", 10)
                        break
                    except RuntimeError:
                        if not left:
                            raise
            start = len(d.stat_lines())
            host, others = HostLoad(d.vm.pid), []
            deadline = time.monotonic() + seconds + 90
            while "cpuquota-sweep: " not in d.log():
                if time.monotonic() > deadline:
                    raise RuntimeError("timed out: the sweep")
                time.sleep(5)
                others.append(round(host.read(), 2))
                if sum(others) * 5 > HostLoad.MAX_CORES * seconds:
                    raise Busy             # its average can no longer be low enough
            if "cpuquota-sweep: done" not in d.log():
                raise RuntimeError("the sweep stopped early")
            samples = d.stats(start)
    if program and sum(s["frame_us"] is not None for s in samples) < len(samples) * 0.8:
        raise RuntimeError("the program was not drawing all along")
    return {"scenario": name, "set": kind, "cpus": cpus, "background": background, "foreground": foreground,
            "program": program, "dwell_s": dwell, "alone": free if program else [], "host_cores": others, "samples": samples}


def show(run):
    print("  quota  n  frame ms (median)  background units")
    for q in sorted({s["quota"] for s in run["samples"]}):
        g = [s for s in run["samples"] if s["quota"] == q and s["complete"]]
        if g:
            print(f"  {q:5.0f} {len(g):2} {statistics.median((s['frame_us'] or 0) for s in g) / 1000:12.1f}"
                  f" {statistics.median(s['bg_units'] for s in g):14.0f}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--game", type=Path)
    p.add_argument("--uelf", nargs="+", default=[], metavar="NAME=FILE")
    p.add_argument("--dwell", type=int, default=DWELL_S, help="seconds per quota level")
    p.add_argument("--only", nargs="+", choices=sorted(SCENARIOS))
    p.add_argument("--runs", type=int, default=1)
    p.add_argument("--first-run", type=int, default=0, help="number of the first run, to add runs to a collection")
    args = p.parse_args()
    uelf = {n: Path(f).resolve(strict=True) for n, f in (u.split("=", 1) for u in args.uelf)}
    if args.game:
        uelf["c"] = args.game.resolve(strict=True)
    iso, seed = args.iso.resolve(strict=True), args.seed.resolve(strict=True)
    args.out.mkdir(parents=True, exist_ok=True)
    for run in range(args.first_run, args.first_run + args.runs):
        for name in args.only or SCENARIOS:
            path = args.out / f"{name}.{run}.json"
            if path.exists():            # an interrupted collection goes on where it was
                continue
            began = time.monotonic()
            failures = 0
            while True:
                wait_until_quiet()
                try:
                    data = collect(iso, seed, name, uelf, args.dwell)
                    break
                except Busy:
                    print(f"{name}: other work used the computer, again", flush=True)
                except RuntimeError as e:
                    failures += 1
                    if failures == 3:
                        raise
                    print(f"{name}: {e}, again", flush=True)
            path.write_text(json.dumps(data))
            print(f"{name} run {run}: {len(data['samples'])} samples in {time.monotonic() - began:.0f} s", flush=True)
            show(data)


if __name__ == "__main__":
    main()
