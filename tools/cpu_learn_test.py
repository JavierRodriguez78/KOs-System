#!/usr/bin/env python3
"""KOs learns by default (#475, kernel/docs/cpu_learning_signal.md), in QEMU.

KOs boots from the seed as it is, so the adaptive service starts in its default
mode: learning, the rule in charge of the background quota with tries of its
own. A light program draws in front of a background load: the rule sees it
fast enough and keeps the quota, which is where tries come (the light programs
of #81, which the rule alone never lowers the quota for). The test checks that:

- the service is learning from boot;
- tries come, of 5 points each, at least 30 windows apart, and the quota stays
  between 20% and 100%;
- the records mark the steps that were tries (explored=1);
- the quota cannot be changed by hand while it learns;
- `cpuadapt observe` gives the quota back at 100%, and `cpuadapt learn` takes
  it again.

usage: cpu_learn_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
from pathlib import Path
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_collect as C  # noqa: E402
from cpu_adaptive_test import QUOTA, Session, fields  # noqa: E402

wait = C.T.wait
TRIES = 2                 # enough to see the gap between them
EXPLORE_GAP = 30          # kExploreGap


def run(iso, seed, work, cpus):
    out = {}
    with C.Desktop(iso, seed, work, cpus, mode="learn") as d:
        s = Session(d)
        out["boot"] = s.status()
        out["boot_log"] = "learning, the rule in charge with tries" in d.log()
        d.command("cpustat record 900", r"cpustat-stream: .*")
        start = len(d.stat_lines())
        d.typ(C.SMALL)
        wait(lambda: any(x["frames"] for x in d.stats(start)[-2:]), "the program's frames", 40)
        shells = d.log().count("Threaded shell created")
        d.click(*C.NEW_TERMINAL)
        wait(lambda: d.log().count("Threaded shell created") > shells, "a new terminal", 20)
        d.command("cpuload 1 900", r"cpuload: \d+ background .*")
        for left in (2, 1, 0):               # under load a click may be lost
            d.click(*C.PROGRAM_BUTTON)
            try:
                wait(lambda: any(x["frames"] for x in d.stats()[-2:]), "the program in front again", 10)
                break
            except RuntimeError:
                if not left:
                    raise
        # p = 0.1 a window once 30 have gone by: about 40 s a try, when the rule
        # wants nothing. The terminal is behind the program, which takes the
        # keys: the log tells.
        wait(lambda: d.log().count("CPU adaptive service: tried") >= TRIES, f"{TRIES} tries", 720)
        out["tried_log"] = d.log().count("CPU adaptive service: tried")
        out["samples"] = d.stats(start)
        d.click(*C.NEW_TERMINAL)             # the program behind: its window takes no more keys
        wait(lambda: d.log().count("Threaded shell created") > shells + 1, "another terminal", 30)
        out["learning"] = s.status()
        d.command("cpustat record 0", r"cpustat-stream: 0 s")
        out["records"] = s.records(64, 64)
        out["by_hand"] = fields(d.command("cpuquota -10", QUOTA))
        out["observe"] = s.status("observe")
        out["quota"] = fields(d.command("cpuquota", QUOTA))
        out["learn"] = s.status("learn")
    return out


def check(r):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    expect(r["boot"]["mode"] == "learn", f"not learning from boot: {r['boot']}")
    expect(r["boot_log"], "no 'learning' line in the boot log")
    expect(int(r["learning"]["tries"]) >= r["tried_log"], f"tries logged {r['tried_log']}: {r['learning']}")
    quotas = [x["quota"] for x in r["samples"]]
    expect(all(20 <= q <= 100 for q in quotas), f"out of bounds: {quotas}")
    expect(any(q < 100 for q in quotas), f"the quota never moved: {quotas}")
    seq = [(x["seq"], x["quota"]) for x in r["samples"]]
    expect(all(abs(a[1] - b[1]) <= 10 for a, b in zip(seq, seq[1:])), f"a change of over 10 points: {quotas}")
    learning = r["learning"]
    expect(learning["mode"] == "learn" and int(learning["tries"]) >= TRIES, f"tries: {learning}")
    expect(int(learning["tries"]) <= len(r["samples"]) // EXPLORE_GAP + 1, f"too many tries: {learning}")
    records = [x for x in r["records"] if {"explored", "pilot", "quota", "cost_us"} <= x.keys()]
    expect(len(records) >= 56, f"only {len(records)} whole records of {len(r['records'])}")
    tried = [x for x in records if x["explored"] == "1"]
    expect(all(x["pilot"] in ("lowered", "raised") for x in tried), f"a try that is no change: {tried}")
    expect(r["by_hand"]["result"] == "refused", f"the quota changed by hand while learning: {r['by_hand']}")
    q = r["quota"]
    expect(r["observe"]["mode"] == "observe" and (q["enabled"], q["quota_pct"]) == ("0", "100.0"),
           f"after observe: {r['observe']} {q}")
    expect(r["learn"]["result"] == "learn" and r["learn"]["mode"] == "learn", f"cpuadapt learn: {r['learn']}")
    print(f"quota while the program drew: {quotas}")
    print("pilot: " + ", ".join(f"{k} {learning[k]}" for k in
                                ("lowered", "raised", "confirmed", "reverted", "tries", "tries_kept")))
    print(f"tries in the last {len(records)} records: {len(tried)}")
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("iso", type=Path)
    ap.add_argument("seed", type=Path)
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--keep", type=Path, help="work folder to keep, with the serial log")
    args = ap.parse_args()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=True)
        r = run(args.iso, args.seed, args.keep, args.cpus)
    else:
        with tempfile.TemporaryDirectory(prefix="kos-learn-test-") as work:
            r = run(args.iso, args.seed, Path(work), args.cpus)
    if args.json:
        args.json.write_text(json.dumps(r, indent=1) + "\n")
    problems = check(r)
    for p in problems:
        print("FAIL:", p)
    print("cpu learning by default: " + ("FAIL" if problems else "PASS"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
