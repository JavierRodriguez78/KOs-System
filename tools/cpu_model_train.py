#!/usr/bin/env python3
"""Trains the adaptive CPU model and compares it with the rule (#81,
kernel/docs/cpu_training.md). Plain Python, no libraries; the same data and
seed give the same weights.

The data come from cpu_model_collect.py. For each scenario, the target quota
is the highest one that keeps the program's frame time within FRAME_SLACK of
its best, among those that leave background work MIN_PROGRESS of what it does
without a limit. A sample's label is the allowed change that goes towards it.
The rule's thresholds are chosen with the same training scenarios. The
evaluation scenarios are read only to report the results.

usage: cpu_model_train.py DATA_DIR [--out DIR] [--epochs N] [--seeds N]
"""
import argparse
import json
import math
import multiprocessing
import random
import statistics
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_file as model_file
import cpu_model_ref as ref

FRAME_SLACK = 1.10                       # decided before taking the data
MIN_PROGRESS = 0.25
ACTIONS = ref.DELTAS
SETTLE = 5                               # windows between changes: the control's cooldown
STEPS = 180                              # windows of each simulated run


# ---- Data ---------------------------------------------------------------------

def features(s):
    """Feature version 2: cpumodel::Features must give the same."""
    frame = 0.0 if s["frame_us"] is None else min(s["frame_us"] / 1000, 1000.0)
    return (s["cpu_pct"], s["ready"] / s["cpus"], frame, s["ram_free_kib"] * 100 / s["ram_total_kib"],
            s["bg_pct"], s["quota"])


def usable(run):
    """Complete samples, without the first one of each quota level: part of
    its window may have had the level before."""
    out, last = [], None
    for s in run["samples"]:
        if s["complete"] and s["quota"] == last and s["cpu_pct"] is not None and s["bg_pct"] is not None:
            out.append(s)
        last = s["quota"]
    return out


def isotonic(values, weights):
    """The closest sequence that never goes down: more quota cannot make the
    program faster, nor background work slower, except as noise."""
    blocks = []
    for v, w in zip(values, weights):
        blocks.append([v, w, 1])
        while len(blocks) > 1 and blocks[-2][0] > blocks[-1][0]:
            v2, w2, n2 = blocks.pop()
            v1, w1, n1 = blocks.pop()
            blocks.append([(v1 * w1 + v2 * w2) / (w1 + w2), w1 + w2, n1 + n2])
    return [v for v, _, n in blocks for _ in range(n)]


class Scenario:
    def __init__(self, runs):
        self.name, self.kind = runs[0]["scenario"], runs[0]["set"]
        self.samples = [s for r in runs for s in usable(r)]
        self.by_quota = {}
        for s in self.samples:
            self.by_quota.setdefault(round(s["quota"]), []).append(s)
        self.levels = sorted(self.by_quota)
        groups = [self.by_quota[q] for q in self.levels]
        size = [len(g) for g in groups]
        self.units = dict(zip(self.levels, isotonic([statistics.mean(s["bg_units"] for s in g) for g in groups], size)))
        self.draws = bool(runs[0]["program"])
        frames = [[s["frame_us"] / 1000 for s in g if s["frame_us"] is not None] for g in groups]
        self.frame = dict(zip(self.levels, isotonic([statistics.mean(f) if f else 0.0 for f in frames], size))) \
            if self.draws else dict.fromkeys(self.levels, 0.0)
        top = self.units[self.levels[-1]]
        allowed = [q for q in self.levels if self.units[q] >= MIN_PROGRESS * top]
        if not self.draws or top == 0:
            self.target = 100            # nobody to help, or nothing to limit
        else:
            best = min(self.frame[q] for q in allowed)
            self.target = max(q for q in allowed if self.frame[q] <= FRAME_SLACK * best)

    def label(self, quota):
        gap = self.target - quota
        step = 10 if gap >= 10 else 5 if gap >= 5 else -10 if gap <= -10 else -5 if gap <= -5 else 0
        return ACTIONS.index(step)


def load(folder):
    runs = {}
    for path in sorted(folder.glob("*.json")):
        run = json.loads(path.read_text())
        runs.setdefault(run["scenario"], []).append(run)
    return [Scenario(r) for r in runs.values()]


# ---- Model --------------------------------------------------------------------

def normal(x):
    return [(v - m) / s for v, m, s in zip(x, ref.MEAN, ref.SCALE)]


def train(job):
    """Softmax cross-entropy with Adam. `data`: (normalised inputs, label, weight)."""
    data, seed, epochs, rate, decay = job
    ni, nh, no = ref.INPUTS, ref.HIDDEN, ref.OUTPUTS
    rng = random.Random(seed)
    p = [rng.gauss(0, math.sqrt(2 / ni)) for _ in range(ni * nh)] + [0.1] * nh + \
        [rng.gauss(0, math.sqrt(1 / nh)) for _ in range(nh * no)] + [0.0] * no
    b1, w2, b2 = ni * nh, ni * nh + nh, ni * nh + nh + nh * no
    m, v, t = [0.0] * len(p), [0.0] * len(p), 0
    order = list(range(len(data)))
    for epoch in range(epochs):
        rng.shuffle(order)
        lr = rate * 0.5 * (1 + math.cos(math.pi * epoch / epochs))
        for at in range(0, len(order), 64):
            batch = [data[i] for i in order[at:at + 64]]
            g = [0.0] * len(p)
            total = sum(b[2] for b in batch)
            for x, y, weight in batch:
                h = []
                for j in range(nh):
                    a = p[b1 + j]
                    for i in range(ni):
                        a += p[j * ni + i] * x[i]
                    h.append(a if a > 0 else 0.0)
                z = []
                for o in range(no):
                    a = p[b2 + o]
                    for j in range(nh):
                        a += p[w2 + o * nh + j] * h[j]
                    z.append(a)
                top = max(z)
                e = [math.exp(a - top) for a in z]
                s = sum(e)
                d = [(e[o] / s - (o == y)) * weight / total for o in range(no)]
                for o in range(no):
                    g[b2 + o] += d[o]
                    for j in range(nh):
                        g[w2 + o * nh + j] += d[o] * h[j]
                for j in range(nh):
                    if h[j] > 0:
                        back = sum(d[o] * p[w2 + o * nh + j] for o in range(no))
                        g[b1 + j] += back
                        for i in range(ni):
                            g[j * ni + i] += back * x[i]
            t += 1
            c1, c2 = 1 - 0.9 ** t, 1 - 0.999 ** t
            for k, gk in enumerate(g):
                m[k] = 0.9 * m[k] + 0.1 * gk
                v[k] = 0.999 * v[k] + 0.001 * gk * gk
                p[k] -= lr * (m[k] / c1 / (math.sqrt(v[k] / c2) + 1e-8) + decay * p[k])
    p = [ref.f32(a) for a in p]
    return ([p[j * ni:(j + 1) * ni] for j in range(nh)], p[b1:w2],
            [p[w2 + o * nh:w2 + (o + 1) * nh] for o in range(no)], p[b2:])


def dataset(scenarios):
    """Every scenario weighs the same, and so does every action over all."""
    rows = [(normal(features(s)), sc.label(round(s["quota"])), 1 / len(sc.samples))
            for sc in scenarios for s in sc.samples]
    share = [sum(w for _, y, w in rows if y == o) for o in range(ref.OUTPUTS)]
    return [(x, y, w / math.sqrt(share[y])) for x, y, w in rows]


# ---- Policies, on the recorded samples --------------------------------------------

class Normal:
    def step(self, s):
        return 0


class Model:
    def __init__(self, weights):
        self.weights = weights

    def step(self, s):
        return ACTIONS[ref.infer(self.weights, features(s))[1]]


class Rule:
    """adaptive::Rule with other thresholds (ms). Keep both the same."""
    def __init__(self, low, high, very_high):
        self.low_ms, self.high_ms, self.very_high_ms = low, high, very_high
        self.high = self.low = 0

    def step(self, s):
        frame = features(s)[2]
        slow = s["frame_us"] is not None and frame >= self.high_ms
        calm = s["frame_us"] is None or frame <= self.low_ms
        self.high = self.high + 1 if slow else 0
        self.low = self.low + 1 if calm else 0
        delta = 0
        if s["quota"] < 100 and s["bg_ticks"] >= 5 and s["bg_units"] == 0:
            delta = 5
        elif self.high >= 2 and s["bg_pct"] >= 5 and s["quota"] > 20:
            delta = -10 if frame >= self.very_high_ms and s["quota"] >= 30 else -5
        elif self.low >= 5 and s["quota"] < 100:
            delta = 5
        if delta:
            self.high = self.low = 0
        return delta


def simulate(sc, policy, seed=81):
    """The policy in charge for STEPS windows. Each window's signals are a
    recorded sample of this scenario at the quota in force. This replays
    measurements; the real closed loop is #83."""
    rng = random.Random(f"{seed}/{sc.name}")
    quota, settle, changes, turns, last = 100, 0, 0, 0, 0
    frame = units = 0.0
    for _ in range(STEPS):
        s = rng.choice(sc.by_quota[quota])
        frame += sc.frame[quota] / STEPS
        units += sc.units[quota] / STEPS
        if settle:
            settle -= 1
            continue
        delta = policy.step(s)
        new = min(100, max(20, quota + delta))
        if new != quota:
            changes += 1
            turns += last * delta < 0
            last, quota, settle = delta, new, SETTLE
    return {"quota": quota, "frame": frame, "units": units, "changes": changes, "turns": turns}


def regret(sc, r):
    """How far from the target, both ways: frame time over its value at the
    target, and background work lost below it. 0 is the target itself."""
    slower = max(0.0, r["frame"] / sc.frame[sc.target] - 1) if sc.frame[sc.target] else 0.0
    lost = max(0.0, 1 - r["units"] / sc.units[sc.target]) if sc.units[sc.target] else 0.0
    return slower + lost


def mean_regret(scenarios, make):
    return statistics.mean(regret(sc, simulate(sc, make(), seed)) for sc in scenarios for seed in (81, 82, 83))


# ---- Main -----------------------------------------------------------------------

def report(scenarios, policies):
    total = {name: [] for name in policies}
    print("| Scenario | Target | Policy | Final quota | Frame time (ms) | Background work | Changes | Reversals | Regret |")
    print("|---|---|---|---|---|---|---|---|---|")
    for sc in scenarios:
        for name, make in policies.items():
            r = simulate(sc, make())
            total[name].append(regret(sc, r))
            frame = f"{r['frame']:.0f}" if sc.draws else "-"
            print(f"| {sc.name} | {sc.target}% | {name} | {r['quota']}% | {frame} | "
                  f"{100 * r['units'] / (sc.units[100] or 1):.0f}% | {r['changes']} | {r['turns']} | {total[name][-1]:.2f} |")
    print("\nmean regret: " + ", ".join(f"{n} {statistics.mean(v):.3f}" for n, v in total.items()))


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("data", type=Path)
    p.add_argument("--out", type=Path)
    p.add_argument("--epochs", type=int, default=60)
    p.add_argument("--seeds", type=int, default=8)
    args = p.parse_args()
    scenarios = load(args.data)
    training = [s for s in scenarios if s.kind == "train"]
    evaluation = [s for s in scenarios if s.kind == "eval"]
    for sc in scenarios:
        print(f"{sc.kind:5} {sc.name:13} {len(sc.samples):4} samples, frame {sc.frame[20]:.0f}-{sc.frame[100]:.0f} ms, "
              f"background {100 * sc.units[20] / (sc.units[100] or 1):.0f}% at quota 20, target {sc.target}%")

    grid = [(lo, hi, vh) for hi in (40, 50, 60, 80, 100, 150, 200) for lo in (20, 30, 40, 50, 60, 80, 100, 150)
            for vh in (100, 150, 200, 300, 400) if lo < hi < vh]
    best_rule = min(grid, key=lambda g: mean_regret(training, lambda: Rule(*g)))
    print(f"rule: low {best_rule[0]}, high {best_rule[1]}, very high {best_rule[2]} ms, "
          f"training regret {mean_regret(training, lambda: Rule(*best_rule)):.3f}")

    data = dataset(training)
    jobs = [(data, seed, args.epochs, 0.01, 1e-4) for seed in range(1, args.seeds + 1)]
    with multiprocessing.Pool(min(len(jobs), multiprocessing.cpu_count() - 1)) as pool:
        models = pool.map(train, jobs)
    scores = [mean_regret(training, lambda: Model(w)) for w in models]
    seed = min(range(len(scores)), key=lambda i: scores[i])
    weights = models[seed]
    print(f"model: seed {seed + 1} of {len(jobs)}, training regret {scores[seed]:.3f} "
          f"(all: {', '.join(f'{s:.3f}' for s in scores)})\n")

    policies = {"normal": Normal, "rule": lambda: Rule(*best_rule), "model": lambda: Model(weights)}
    print("## Training scenarios\n")
    report(training, policies)
    print("\n## Evaluation scenarios (never used to choose anything)\n")
    report(evaluation, policies)
    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        raw = ref.serialize(*weights)
        (args.out / "cpu_model.bin").write_bytes(raw)
        (args.out / "cpu_model.json").write_text(json.dumps({
            "format_version": 1, "feature_version": 2, "model_version": 1, "seed": seed + 1, "epochs": args.epochs,
            "mean": ref.MEAN, "scale": ref.SCALE, "rule_ms": best_rule,
            "frame_slack": FRAME_SLACK, "min_progress": MIN_PROGRESS,
            "scenarios": {s.name: {"set": s.kind, "target": s.target} for s in scenarios},
            "weights": struct.unpack("<101f", raw)}, indent=1) + "\n")
        w1, b1, w2, b2 = weights      # the same weights as a model file of format 2 (#274)
        (args.out / "cpu_model.mdl").write_bytes(
            model_file.pack([(w1, b1), (w2, b2)], ref.MEAN, ref.SCALE, model_version=1, trained=True))


if __name__ == "__main__":
    main()
