#!/usr/bin/env python3
"""The input latency with the adaptive CPU service observing and without it
(#83, kernel/docs/cpu_adaptive.md).

Under a background load and with the mouse moving, it turns the service on and
off in blocks, so that neither state is always measured first. The second boot
has the opposite order. One value per block: the median p95 of 8 windows.
Nothing else should use the computer.

usage: cpu_adaptive_latency.py ISO SEED OUT.json [--cpus N]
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
from cpu_adaptive_test import Session, p95  # noqa: E402

ORDERS = ("off on on off off on on off", "on off off on on off off on")


def measure(iso, seed, boot, order, cpus):
    blocks, others = [], []
    with tempfile.TemporaryDirectory(prefix="kos-latency-") as work, C.Desktop(iso, seed, Path(work), cpus) as d:
        s = Session(d)
        d.start_mouse()
        d.command(f"cpuload {cpus} 600", r"cpuload: \d+ background .*")
        host = C.HostLoad(d.vm.pid)
        for state in order.split():
            s.status(state)
            s.until(lambda f: f["running"] == ("1" if state == "on" else "0"), state)
            time.sleep(9)                    # whole windows with no typing in them
            samples = s.samples(8)
            if any(x["bg_units"] == 0 for x in samples):
                raise RuntimeError("the load ended too early")
            blocks.append({"boot": boot, "service": state, "p95_ms": p95(samples) / 1000})
            others.append(host.read())
    if statistics.mean(others) > C.HostLoad.MAX_CORES:
        raise C.Busy
    return blocks


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("out", type=Path)
    p.add_argument("--cpus", type=int, default=2)
    args = p.parse_args()
    blocks = []
    for boot, order in enumerate(ORDERS):
        for attempt in range(3):
            C.wait_until_quiet()
            try:
                got = measure(args.iso.resolve(), args.seed.resolve(), boot, order, args.cpus)
                break
            except (C.Busy, RuntimeError) as e:
                print(f"boot {boot}: {str(e) or 'other work used the computer'}, again", flush=True)
        else:
            sys.exit("no good run in 3 attempts")
        blocks += got
        print(f"boot {boot}: " + ", ".join(f"{b['service']} {b['p95_ms']:.1f}" for b in got), flush=True)
    args.out.write_text(json.dumps(blocks, indent=2))
    for state in ("off", "on"):
        v = [b["p95_ms"] for b in blocks if b["service"] == state]
        print(f"service {state}: median {statistics.median(v):.1f} ms, mean {statistics.mean(v):.1f}, "
              f"from {min(v):.1f} to {max(v):.1f}, {len(v)} blocks")


if __name__ == "__main__":
    main()
