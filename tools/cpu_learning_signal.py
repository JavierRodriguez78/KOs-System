#!/usr/bin/env python3
"""Validates the learning signal on #81's recorded sweeps (#475,
kernel/docs/cpu_learning_signal.md). Plain Python, no libraries.

The rule of #81 runs each scenario, with and without exploration, replaying
recorded samples as cpu_model_train.py does. At each window the signal's label
is worked out only from what was seen so far, and compared with the label of
the whole sweep. The cost of exploring is #81's regret against the rule alone.

usage: cpu_learning_signal.py [DATA_DIR] [--json FILE]
DATA_DIR defaults to the 50 runs in tools/fixtures/cpu_model_279/data.tar.xz.
"""
import argparse
import json
import random
import statistics
import sys
import tarfile
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_train as train  # noqa: E402

FIXTURE = Path(__file__).resolve().parent / "fixtures" / "cpu_model_279" / "data.tar.xz"

# Decided in cpu_learning_signal.md before measuring
EXPLORE_STEP = 5
EXPLORE_GAP = 30                 # windows between tries, at least
PROBABILITIES = (0.0, 0.05, 0.1, 0.2)
SKIP = 1                         # the window after a change is not an observation (#474)
READY_CHANGE = 2                 # kReadyChange (#83)
BLOCK = 5                        # kMeasureWindows: ready tasks are compared as means
SEEDS = (81, 82, 83)


def mean(v):
    """Summed in order, as cpu_learn.cpp does (statistics.mean rounds otherwise)"""
    return sum(v) / len(v)


def quota_pct(permille):
    return (permille + 5) // 10


def direction(delta):
    return (delta > 0) - (delta < 0)


class Signal:
    """The curves of one load, from the windows seen so far"""

    def __init__(self, draws):
        self.draws = draws
        self.frames, self.units = {}, {}

    def observe(self, quota, s):
        self.units.setdefault(quota, []).append(s["bg_units"])
        if s["frame_us"] is not None:
            self.frames.setdefault(quota, []).append(s["frame_us"] / 1000)

    def target(self):
        """#81's target over the observed quotas, or None without 100%"""
        levels = sorted(self.units)
        if 100 not in self.units:
            return None
        size = [len(self.units[q]) for q in levels]
        units = dict(zip(levels, train.isotonic([mean(self.units[q]) for q in levels], size)))
        top = units[100]
        if not self.draws or top == 0:
            return 100
        allowed = [q for q in levels if units[q] >= train.MIN_PROGRESS * top]
        seen = [q for q in levels if self.frames.get(q)]
        if not seen:
            return 100
        frame = dict(zip(seen, train.isotonic([mean(self.frames[q]) for q in seen],
                                              [len(self.frames[q]) for q in seen])))
        allowed = [q for q in allowed if q in frame]
        if not allowed:
            return 100
        best = min(frame[q] for q in allowed)
        return max(q for q in allowed if frame[q] <= train.FRAME_SLACK * best)

    def label(self, quota):
        t = self.target()
        if t is None:
            return None
        gap = t - quota
        return 10 if gap >= 10 else 5 if gap >= 5 else -10 if gap <= -10 else -5 if gap <= -5 else 0


# ---- The signal on the store's records (#474), for #476 ----------------------

NONE32 = 0xFFFFFFFF


def loads(records):
    """Splits records (sorted by number) into loads, as the pilot tells loads
    apart: means over blocks of BLOCK windows, and after a change the anchor
    is measured again, from the next whole block"""
    groups, cur, anchor, start = [], [], None, 0
    for e in records:
        if cur and (e["boot"] != cur[-1]["boot"] or e["number"] != cur[-1]["number"] + 1
                    or e["cpus"] != cur[-1]["cpus"]):
            groups.append(cur)
            cur, anchor, start = [], None, 0
        cur.append(e)
        if (len(cur) - start) % BLOCK:
            continue
        block = cur[-BLOCK:]
        ready = statistics.mean(x["ready_tasks"] for x in block)
        draws = any(x["frame_us"] != NONE32 for x in block)
        reduced = any(0 <= x["quota_permille"] < 1000 for x in block)
        if anchor is None:
            anchor = (ready, draws)
            continue
        margin = READY_CHANGE + (e["cpus"] if reduced else 0)
        if abs(ready - anchor[0]) > margin or draws != anchor[1]:
            if cur[:-BLOCK]:
                groups.append(cur[:-BLOCK])
            cur, anchor, start = block, None, BLOCK
    if cur:
        groups.append(cur)
    return groups


def label_records(records):
    """Each record with its signal label (-10..10), or None when its load has
    no observation at 100%. Observations: whole outcomes whose quota did not
    move within them."""
    out = []
    for group in loads(records):
        draws = any(e["frame_us"] != NONE32 for e in group)
        signal = Signal(draws)
        for e in group:
            if e["windows"] == 5 and not e["flags"] & 1 and 1000 >= e["quota_end_permille"] == e["quota_permille"] >= 0:
                q = quota_pct(e["quota_end_permille"])
                per_window = e["background_units_sum"] / e["windows"]
                frame = None if e["mean_frame_us"] == NONE32 else e["mean_frame_us"]
                signal.observe(q, {"bg_units": per_window, "frame_us": frame})
        for e in group:
            q = quota_pct(e["quota_permille"]) if e["quota_permille"] >= 0 else None
            out.append((e, None if q is None else signal.label(q)))
    return out


def selftest():
    def rec(n, quota, frame, units, ready=4, boot=1):
        return {"number": n, "boot": boot, "cpus": 2, "ready_tasks": ready, "quota_permille": quota,
                "quota_end_permille": quota, "frame_us": frame, "mean_frame_us": frame, "windows": 5,
                "flags": 0, "background_units_sum": units * 5}
    # A program at 100 ms with the quota at 100%, 60 ms at 50% and 58 ms at 40%:
    # the target is 50% (58 * 1.1 > 60), work at 40% still above 25%
    recs = [rec(i + 1, 1000, 100000, 800) for i in range(10)]
    recs += [rec(i + 11, 500, 60000, 400) for i in range(10)]
    recs += [rec(i + 21, 400, 58000, 300) for i in range(10)]
    got = label_records(recs)
    assert {l for e, l in got if e["quota_permille"] == 1000} == {-10}, got[:1]
    assert {l for e, l in got if e["quota_permille"] == 500} == {0}
    assert {l for e, l in got if e["quota_permille"] == 400} == {10}
    # No program drawing: the target is 100%
    idle = [rec(i + 1, 1000 if i < 6 else 800, NONE32, 500) for i in range(12)]
    assert {l for e, l in label_records(idle) if e["quota_permille"] == 800} == {10}
    # Without observations at 100% there is no label
    assert {l for e, l in label_records([rec(i + 1, 600, 50000, 300) for i in range(8)])} == {None}
    # A new boot, or a gap, is a new load
    assert len(loads(recs[:5] + [rec(6, 1000, 100000, 800, boot=2)])) == 2
    assert len(loads(recs[:5] + recs[6:9])) == 2
    # Many more ready tasks: another load; a few more at a reduced quota: the same
    busy = recs[:10] + [rec(i + 11, 1000, 100000, 800, ready=12) for i in range(10)]
    assert len(loads(busy)) == 2
    assert len(loads(recs[:20])) == 1
    # A change in the middle of a block splits once, not twice
    shifted = recs[:8] + [rec(i + 9, 1000, 100000, 800, ready=12) for i in range(17)]
    assert len(loads(shifted)) == 2, [len(g) for g in loads(shifted)]
    print("cpu_learning_signal.py selftest: ok")


def run(sc, rule_ms, p, seed, steps_total=train.STEPS):
    """The rule in charge for steps_total windows, exploring with probability p"""
    rng = random.Random(f"{seed}/{sc.name}/{p}")
    explore_rng = random.Random(f"explore/{seed}/{sc.name}/{p}")
    rule = train.Rule(*rule_ms)
    signal = Signal(sc.draws)
    quota, settle, skip, since_try = 100, 0, 0, steps_total
    frame = units = 0.0
    right = exact = unlabelled = steps = tries = 0
    visited = set()
    for _ in range(steps_total):
        s = rng.choice(sc.by_quota[quota])
        frame += sc.frame[quota] / steps_total
        units += sc.units[quota] / steps_total
        visited.add(quota)
        if skip:
            skip -= 1
        else:
            signal.observe(quota, s)
        # The label of this window's step, from what was seen up to it
        steps += 1
        guess = signal.label(quota)
        truth = train.ACTIONS[sc.label(quota)]
        if guess is None:
            unlabelled += 1
        else:
            right += direction(guess) == direction(truth)
            exact += guess == truth
        since_try += 1
        if settle:
            settle -= 1
            continue
        delta = rule.step(s)
        if delta == 0 and p and since_try >= EXPLORE_GAP and explore_rng.random() < p:
            options = [d for d in (-EXPLORE_STEP, EXPLORE_STEP) if 20 <= quota + d <= 100]
            delta = explore_rng.choice(options)
            since_try = 0
            tries += 1
        new = min(100, max(20, quota + delta))
        if new != quota:
            quota, settle, skip = new, train.SETTLE, SKIP
    labelled = steps - unlabelled
    return {"regret": train.regret(sc, {"frame": frame, "units": units}), "frame": frame, "units": units,
            "direction": right / labelled if labelled else None,
            "exact": exact / labelled if labelled else None,
            "unlabelled": unlabelled / steps, "tries": tries, "levels": len(visited),
            "target_seen": signal.target(), "target": sc.target}


def splits(runs):
    """How often the grouping of loads splits one recorded run"""
    out = []
    for r in runs:
        samples = [s for s in r["samples"] if s["complete"]]
        as_records = [{"number": n + 1, "boot": 1, "cpus": r["cpus"], "ready_tasks": s["ready"],
                       "frame_us": NONE32 if s["frame_us"] is None else s["frame_us"],
                       "quota_permille": round(s["quota"] * 10)} for n, s in enumerate(samples)]
        out.append(len(loads(as_records)) - 1)
    return out


def load_runs(folder):
    runs = {}
    for path in sorted(folder.glob("*.json")):
        run_ = json.loads(path.read_text())
        runs.setdefault(run_["scenario"], []).append(run_)
    return runs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("data", type=Path, nargs="?")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--json", type=Path)
    args = ap.parse_args()
    if args.selftest:
        selftest()
        return
    with tempfile.TemporaryDirectory(prefix="kos-signal-") as tmp:
        folder = args.data
        if folder is None:
            with tarfile.open(FIXTURE) as t:
                t.extractall(tmp, filter="data")
            folder = Path(tmp) / "data279"
        scenarios = train.load(folder)
        raw = load_runs(folder)

    sets = ("train", "val", "eval")
    training = [s for s in scenarios if s.kind == "train"]
    grid = [(lo, hi, vh) for hi in (40, 50, 60, 80, 100, 150, 200) for lo in (20, 30, 40, 50, 60, 80, 100, 150)
            for vh in (100, 150, 200, 300, 400) if lo < hi < vh]
    rule_ms = min(grid, key=lambda g: train.mean_regret(training, lambda: train.Rule(*g)))
    print(f"rule thresholds (from training): {rule_ms} ms\n")

    result = {"rule_ms": rule_ms, "by_p": {}, "scenarios": {}}
    print("| p | Set | Scenarios | Direction right | Exact | No label | Tries per run | Quotas visited | Frame time vs rule alone | Background work vs rule alone | Regret | Regret, rule alone |")
    print("|---|---|---|---|---|---|---|---|---|---|---|---|")
    base = {}
    base_all = {}
    for p in PROBABILITIES:
        result["by_p"][p] = {}
        for kind in sets:
            group = [sc for sc in scenarios if sc.kind == kind]
            runs_ = {sc.name: [run(sc, rule_ms, p, seed) for seed in SEEDS] for sc in group}
            flat = [r for v in runs_.values() for r in v]
            if p == 0:
                base_runs = {name: v for name, v in runs_.items()}
                base_all[kind] = base_runs
            ratio_f = [r["frame"] / b["frame"] for name, v in runs_.items() for r, b in zip(v, base_all[kind][name])
                       if b["frame"] > 0]
            ratio_u = [r["units"] / b["units"] for name, v in runs_.items() for r, b in zip(v, base_all[kind][name])
                       if b["units"] > 0]
            row = {
                "frame_vs_rule": statistics.mean(ratio_f) if ratio_f else None,
                "units_vs_rule": statistics.mean(ratio_u) if ratio_u else None,
                "direction": statistics.mean(r["direction"] for r in flat if r["direction"] is not None),
                "exact": statistics.mean(r["exact"] for r in flat if r["exact"] is not None),
                "unlabelled": statistics.mean(r["unlabelled"] for r in flat),
                "tries": statistics.mean(r["tries"] for r in flat),
                "levels": statistics.mean(r["levels"] for r in flat),
                "regret": statistics.mean(r["regret"] for r in flat),
            }
            if p == 0:
                base[kind] = row["regret"]
            row["regret_rule"] = base[kind]
            result["by_p"][p][kind] = row
            for name, v in runs_.items():
                result["scenarios"].setdefault(name, {})[str(p)] = v
            print(f"| {p} | {kind} | {len(group)} | {100 * row['direction']:.1f}% | {100 * row['exact']:.1f}% | "
                  f"{100 * row['unlabelled']:.1f}% | {row['tries']:.1f} | {row['levels']:.1f} | "
                  f"{100 * (row['frame_vs_rule'] - 1):+.1f}% | {100 * (row['units_vs_rule'] - 1):+.1f}% | "
                  f"{row['regret']:.3f} | {row['regret_rule']:.3f} |")

    s = splits([r for v in raw.values() for r in v])
    result["load_splits"] = {"runs": len(s), "split_runs": sum(n > 0 for n in s), "splits": sum(s)}
    print(f"\nloads: {sum(n > 0 for n in s)} of {len(s)} recorded runs split by the grouping, {sum(s)} splits in all")
    print("\n| Scenario | Set | Target | Target seen, p=0 | p=0.1 |")
    print("|---|---|---|---|---|")
    for sc in scenarios:
        v = result["scenarios"][sc.name]
        seen0 = sorted({r["target_seen"] for r in v["0.0"]})
        seen1 = sorted({r["target_seen"] for r in v["0.1"]})
        print(f"| {sc.name} | {sc.kind} | {sc.target}% | {seen0} | {seen1} |")
    # Not decided before measuring: how the same signal does with more time
    # under one load. Reported apart, and nothing is chosen with it.
    print("\n## Afterwards: longer runs (not decided before measuring)\n")
    print("| Windows | p | Set | Direction right | Exact | Regret |")
    print("|---|---|---|---|---|---|")
    result["longer"] = {}
    for steps_total in (900, 1800):
        for p in (0.0, 0.1):
            for kind in sets:
                group = [sc for sc in scenarios if sc.kind == kind]
                flat = [run(sc, rule_ms, p, seed, steps_total) for sc in group for seed in SEEDS]
                row = {"direction": statistics.mean(r["direction"] for r in flat),
                       "exact": statistics.mean(r["exact"] for r in flat),
                       "regret": statistics.mean(r["regret"] for r in flat)}
                result["longer"][f"{steps_total}/{p}/{kind}"] = row
                print(f"| {steps_total} | {p} | {kind} | {100 * row['direction']:.1f}% | {100 * row['exact']:.1f}% | {row['regret']:.3f} |")
    if args.json:
        args.json.write_text(json.dumps(result, indent=1) + "\n")


if __name__ == "__main__":
    main()
