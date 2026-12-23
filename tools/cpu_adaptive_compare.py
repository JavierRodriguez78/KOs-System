#!/usr/bin/env python3
"""The normal policy against the rule in charge of the quota, in KOs under
QEMU (#83, kernel/docs/cpu_adaptive.md).

Each run boots KOs, starts a program that draws and a fixed load, and takes
SECONDS of telemetry. The same scenarios run with the quota at 100% and with
`cpuadapt active rule`. One at a time: nothing else should use the computer.

usage: cpu_adaptive_compare.py ISO SEED OUT_DIR --game FILE [--only NAME ...] [--policy NAME] [--runs N] [--seconds N]
"""
import argparse
import json
from pathlib import Path
import statistics
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_collect as C  # noqa: E402
from cpu_adaptive_test import Session  # noqa: E402

# The evaluation's scenarios that draw, and the desktop without a load
SCENARIOS = {n: v[1:] for n, v in C.SCENARIOS.items() if v[0] == "eval" and v[4]}
SCENARIOS["game-2-0"] = (2, 0, 0, C.GAME)
# The same load as game-2-6, this many seconds on and as many off
BURSTS = {"game-2-6-burst30": 30}
SCENARIOS["game-2-6-burst30"] = SCENARIOS["game-2-6"]
POLICIES = ("normal", "rule")
wait = C.T.wait


def measure(iso, seed, name, policy, seconds):
    cpus, background, foreground, program = SCENARIOS[name]
    with tempfile.TemporaryDirectory(prefix="kos-compare-") as work, C.Desktop(iso, seed, Path(work), cpus) as d:
        s = Session(d)

        def drawing():
            return any(x["frames"] for x in d.stats()[-2:])

        d.command(f"cpustat record {seconds + 240}", r"cpustat-stream: .*")
        d.typ(program)
        wait(drawing, "the program's frames", 40)
        shells = d.log().count("Threaded shell created")
        d.click(*C.NEW_TERMINAL)
        wait(lambda: d.log().count("Threaded shell created") > shells, "a new terminal", 20)
        if policy == "rule" and s.status("active rule")["mode"] != "rule":
            raise RuntimeError("the rule is not in charge")
        if foreground:
            d.command(f"cpuload {foreground} {seconds + 200} fg", r"cpuload: \d+ foreground .*")
        if background:
            burst = f" {BURSTS[name]}" if name in BURSTS else ""
            d.command(f"cpuload {background} {seconds + 200}{burst}", r"cpuload: \d+ background .*")
        for left in (2, 1, 0):               # under load a click may be lost
            d.click(*C.PROGRAM_BUTTON)
            try:
                wait(drawing, "the program in front again", 10)
                break
            except RuntimeError:
                if not left:
                    raise
        start, host, others = len(d.stat_lines()), C.HostLoad(d.vm.pid), []
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            time.sleep(5)
            others.append(round(host.read(), 2))
            if sum(others) * 5 > C.HostLoad.MAX_CORES * seconds:
                raise C.Busy
        samples = d.stats(start)
        d.click(*C.NEW_TERMINAL)
        time.sleep(2)
        status = s.status()
        try:
            records = s.records(64)
        except RuntimeError:
            records = []                     # only for looking into a run: not worth repeating it
    if sum(x["frame_us"] is not None for x in samples) < len(samples) * 0.8:
        raise RuntimeError("the program was not drawing all along")
    return {"scenario": name, "policy": policy, "seconds": seconds, "host_cores": others,
            "samples": samples, "status": status, "records": records}


def summary(run):
    """The second half: the first is the way down"""
    whole = [x for x in run["samples"] if x["complete"]]
    late = whole[len(whole) // 2:]
    q = [x["quota"] for x in run["samples"]]
    return {"frame_ms": statistics.mean(x["frame_us"] for x in late if x["frame_us"]) / 1000,
            "units": statistics.mean(x["bg_units"] for x in late), "quota": statistics.mean(x["quota"] for x in late),
            "changes": sum(a != b for a, b in zip(q, q[1:])), "lowest": min(q)}


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--game", type=Path, required=True)
    p.add_argument("--only", nargs="+", choices=sorted(SCENARIOS))
    p.add_argument("--policy", choices=POLICIES, help="only this one")
    p.add_argument("--runs", type=int, default=1)
    p.add_argument("--seconds", type=int, default=240)
    args = p.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kos-compare-") as disk:
        seed = C.with_game(args.seed, args.game, disk)
        for n in range(args.runs):
            for name in args.only or SCENARIOS:
                for policy in [args.policy] if args.policy else POLICIES if n % 2 == 0 else POLICIES[::-1]:
                    path, failures = args.out / f"{name}.{policy}.{n}.json", 0
                    while not path.exists():
                        C.wait_until_quiet()
                        try:
                            path.write_text(json.dumps(measure(args.iso.resolve(), seed, name, policy, args.seconds)))
                        except C.Busy:
                            print(f"{name} {policy}: other work used the computer, again", flush=True)
                        except RuntimeError as e:
                            failures += 1
                            if failures == 3:
                                raise
                            print(f"{name} {policy}: {e}, again", flush=True)
                    run = json.loads(path.read_text())
                    r, t = summary(run), run["status"]
                    print(f"{name:13} {policy:6} run {n}: frame {r['frame_ms']:.0f} ms, background {r['units']:.0f}, "
                          f"quota {r['quota']:.0f}% (lowest {r['lowest']:.0f}%), changes {r['changes']}, "
                          f"confirmed {t['confirmed']}, reverted {t['reverted']}", flush=True)


if __name__ == "__main__":
    main()
