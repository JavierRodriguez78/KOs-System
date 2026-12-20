#!/usr/bin/env python3
"""The adaptive CPU service's active mode in QEMU (#83, kernel/docs/cpu_adaptive.md).

A program draws in front of a background load. The test checks that the model
is refused while its weights are not trained, that the rule lowers the quota
one change at a time and within its bounds, that the quota goes back to 100%
by itself when the program is no longer in front, and that `cpuadapt off`
leaves the control off at 100%.

usage: cpu_adaptive_active_test.py ISO SEED [--cpus N]
"""
import argparse
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_collect as C  # noqa: E402
from cpu_adaptive_test import QUOTA, Session, fields  # noqa: E402

wait = C.T.wait


def run(iso, seed, work, cpus):
    out = {}
    with C.Desktop(iso, seed, work, cpus) as d:
        s = Session(d)

        def drawing():
            return any(x["frames"] for x in d.stats()[-2:])

        d.command("cpustat stream 600", r"cpustat-stream: .*")
        d.typ(C.CUBE)
        wait(drawing, "the program's frames", 40)
        shells = d.log().count("Threaded shell created")
        d.click(*C.NEW_TERMINAL)
        wait(lambda: d.log().count("Threaded shell created") > shells, "a new terminal", 20)
        out["observing"] = s.status()
        out["model"] = s.status("active model")
        out["rule"] = s.status("active rule")
        d.command(f"cpuload {cpus * 4} 500", r"cpuload: \d+ background .*")
        for left in (2, 1, 0):               # under load a click may be lost
            d.click(*C.PROGRAM_BUTTON)
            try:
                wait(drawing, "the program in front again", 10)
                break
            except RuntimeError:
                if not left:
                    raise
        start = len(d.stat_lines())
        wait(lambda: sum(x["quota"] <= 80 for x in d.stats(start)) >= 3, "a lower quota", 150)
        out["samples"] = d.stats(start)
        behind = len(d.stat_lines())
        d.click(*C.NEW_TERMINAL)             # another window in front: nothing draws there
        wait(lambda: any(x["quota"] == 100 for x in d.stats(behind)), "the quota back at 100%", 40)
        out["after"] = s.status()
        # It shares the serial port with the records, and could split one
        d.command("cpustat stream 0", r"cpustat-stream: 0 s")
        out["records"] = s.records(64, 64)
        out["off"] = s.status("off")
        out["quota"] = fields(d.command("cpuquota", QUOTA))
    return out


def check(r):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    expect(r["observing"]["mode"] == "observe", f"not observing by default: {r['observing']}")
    expect(r["model"]["result"] == "refused" and r["model"]["mode"] == "observe", f"untrained model: {r['model']}")
    expect(r["rule"]["result"] == "active" and r["rule"]["mode"] == "rule", f"active rule: {r['rule']}")
    quotas = [x["quota"] for x in r["samples"]]
    expect(all(20 <= q <= 100 for q in quotas), f"out of bounds: {quotas}")
    seq = [(x["seq"], x["quota"]) for x in r["samples"]]
    downs = [b[0] for a, b in zip(seq, seq[1:]) if b[1] < a[1]]
    expect(all(a[1] - b[1] <= 10 for a, b in zip(seq, seq[1:])), f"a change of over 10 points: {quotas}")
    expect(all(b - a >= 5 for a, b in zip(downs, downs[1:])), f"changes less than 5 windows apart: {downs}")
    # The sample stream writes to the same serial port and can split a record
    records = [x for x in r["records"] if {"rule_outcome", "model_outcome", "pilot", "cost_us"} <= x.keys()]
    expect(len(records) >= 56, f"only {len(records)} whole records of {len(r['records'])}")
    after = r["after"]
    expect(int(after["lowered"]) >= 2 and int(after["reverted"]) >= 1, f"totals: {after}")
    expect(any(x["rule_outcome"] == "applied" or x["pilot"] == "lowered" for x in records), "no change in the records")
    expect(all(x["model_outcome"] != "applied" for x in records), "the model changed the quota")
    q = r["quota"]
    expect(r["off"]["mode"] == "observe" and (q["enabled"], q["quota_pct"]) == ("0", "100.0"), f"after off: {q}")
    print(f"quota while the program drew: {quotas}")
    print("pilot: " + ", ".join(f"{k} {after[k]}" for k in ("lowered", "raised", "confirmed", "reverted", "refused")))
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--cpus", type=int, default=2)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-active-") as work:
        problems = check(run(args.iso.resolve(), args.seed.resolve(), Path(work), args.cpus))
    for line in problems:
        print("FAIL:", line)
    print(f"CPU adaptive service, active mode: {'FAIL' if problems else 'PASS'} ({args.cpus} vCPU)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
