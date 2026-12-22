#!/usr/bin/env python3
"""Trains adaptive CPU models of several sizes and compares them (#279,
kernel/docs/cpu_training.md#larger-models).

The data, the target, the labels, the rule and the replay are those of
cpu_model_train.py (#81). Every size is trained with the same procedure, the
same seeds and the same epochs. Scenarios are in three sets that never mix:
training chooses the weights and the rule's thresholds, validation chooses
the size and then the seed, and evaluation is only reported.

Plain Python, no libraries: the same data, Python version and arguments give
the same weights. A model of 6-256-256-5 takes about an hour per seed.

usage: cpu_model_sizes.py DATA_DIR [--out DIR] [--sizes 8 24 16,16 ...]
                          [--seeds N] [--epochs N] [--v1 tools/cpu_model_v1.json]
       cpu_model_sizes.py selftest    (telemetry_tests: training and published files)

Each size is a list of hidden widths: 8 is the 6-8-5 network of #81 and
16,16 is 6-16-16-5.
"""
import argparse
import hashlib
import json
import math
import multiprocessing
import random
import statistics
import sys
from itertools import repeat
from operator import add, mul
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_file as model_file
import cpu_model_ref as ref
import cpu_model_train as base

SIZES = ("8", "16", "24", "32", "64", "16,16", "32,32", "64,64", "128,128", "256,256")
RATE, DECAY, BATCH = 0.01, 1e-4, 64       # those of #81
SIM_SEEDS = (81, 82, 83)


def widths_of(size):
    return [ref.INPUTS] + [int(w) for w in size.split(",")] + [ref.OUTPUTS]


def name_of(widths):
    return "-".join(map(str, widths))


# ---- Training -------------------------------------------------------------------

def forward(layers, x):
    """The inputs of every layer and the scores"""
    acts, v = [x], x
    last = len(layers) - 1
    for l, (W, b) in enumerate(layers):
        z = [sum(map(mul, row, v), bj) for row, bj in zip(W, b)]
        v = z if l == last else [a if a > 0 else 0.0 for a in z]
        acts.append(v)
    return acts


def train(job):
    """Softmax cross-entropy with Adam, cosine rate and weight decay, as in
    #81 but for any number of hidden layers. `data`: (inputs, label, weight)."""
    data, widths, seed, epochs = job
    rng = random.Random(seed)
    layers = []
    for l in range(len(widths) - 1):
        n_in, n_out, hidden = widths[l], widths[l + 1], l + 2 < len(widths)
        sd = math.sqrt((2 if hidden else 1) / n_in)
        W = [[rng.gauss(0, sd) for _ in range(n_in)] for _ in range(n_out)]
        layers.append((W, [0.1 if hidden else 0.0] * n_out))
    moments = [([[0.0] * len(W[0]) for _ in W], [0.0] * len(b), [[0.0] * len(W[0]) for _ in W], [0.0] * len(b))
               for W, b in layers]
    order, t = list(range(len(data))), 0
    for epoch in range(epochs):
        rng.shuffle(order)
        lr = RATE * 0.5 * (1 + math.cos(math.pi * epoch / epochs))
        for at in range(0, len(order), BATCH):
            batch = [data[i] for i in order[at:at + BATCH]]
            total = sum(b[2] for b in batch)
            grads = [([[0.0] * len(W[0]) for _ in W], [0.0] * len(b)) for W, b in layers]
            for x, y, weight in batch:
                acts = forward(layers, x)
                z = acts[-1]
                top = max(z)
                e = [math.exp(a - top) for a in z]
                s = sum(e)
                delta = [(e[o] / s - (o == y)) * weight / total for o in range(len(z))]
                for l in range(len(layers) - 1, -1, -1):
                    W, _ = layers[l]
                    gW, gb = grads[l]
                    inp = acts[l]
                    for j, dj in enumerate(delta):
                        if dj:
                            gb[j] += dj
                            gW[j] = list(map(add, gW[j], map(mul, inp, repeat(dj))))
                    if l:
                        back = [0.0] * len(inp)
                        for j, dj in enumerate(delta):
                            if dj:
                                back = list(map(add, back, map(mul, W[j], repeat(dj))))
                        delta = [d if a > 0 else 0.0 for d, a in zip(back, inp)]
            t += 1
            c1, c2 = 1 - 0.9 ** t, 1 - 0.999 ** t
            for (W, b), (gW, gb), (mW, mb, vW, vb) in zip(layers, grads, moments):
                for p, g, m, v in [(b, gb, mb, vb)] + list(zip(W, gW, mW, vW)):
                    for k, gk in enumerate(g):
                        m[k] = 0.9 * m[k] + 0.1 * gk
                        v[k] = 0.999 * v[k] + 0.001 * gk * gk
                        p[k] -= lr * (m[k] / c1 / (math.sqrt(v[k] / c2) + 1e-8) + DECAY * p[k])
    return [([[ref.f32(a) for a in row] for row in W], [ref.f32(a) for a in b]) for W, b in layers]


# ---- Policy and scores ----------------------------------------------------------

class Net:
    """The model's policy with weights of any shape, in float32 as in KOs"""
    def __init__(self, layers):
        self.layers = layers

    def step(self, s):
        x = [(ref.f32(v) - m) / sc for v, m, sc in zip(base.features(s), ref.MEAN, ref.SCALE)]
        return base.ACTIONS[ref.choose(forward(self.layers, x)[-1])]


def regrets(scenarios, make):
    """Mean regret of each scenario over the replay's seeds"""
    return {sc.name: statistics.mean(base.regret(sc, base.simulate(sc, make(), s)) for s in SIM_SEEDS)
            for sc in scenarios}


def mean(d):
    return statistics.mean(d.values())


def spread(values):
    m = statistics.mean(values)
    sd = statistics.stdev(values) if len(values) > 1 else 0.0
    return f"{m:.3f} ± {sd:.3f} ({min(values):.3f}–{max(values):.3f})"


def paired_interval(diff, rounds=10000):
    """95% bootstrap interval of the mean of paired differences, with a fixed seed"""
    rng = random.Random(279)
    means = sorted(statistics.mean(rng.choices(diff, k=len(diff))) for _ in range(rounds))
    return means[int(0.025 * rounds)], means[int(0.975 * rounds) - 1]


def score(job):
    """Validation and evaluation regrets of one trained model"""
    layers, val, ev = job
    return regrets(val, lambda: Net(layers)), regrets(ev, lambda: Net(layers))


# ---- Self-test ----------------------------------------------------------------------

PUBLISHED = Path(__file__).resolve().parent / "fixtures" / "cpu_model_279"


def selftest():
    rng = random.Random(279)
    data = [([rng.uniform(-2, 2) for _ in range(ref.INPUTS)], rng.randrange(ref.OUTPUTS), rng.uniform(0.5, 1))
            for _ in range(150)]
    # 6-8-5 gives the weights of #81's own training
    w1, b1, w2, b2 = base.train((data, 7, 2, RATE, DECAY))
    (gw1, gb1), (gw2, gb2) = train((data, [6, 8, 5], 7, 2))
    assert (w1, b1, w2, b2) == (gw1, gb1, gw2, gb2), "6-8-5 differs from cpu_model_train.py"
    # A deeper net learns: its loss goes down
    def loss(layers):
        out = 0.0
        for x, y, w in data:
            z = forward(layers, x)[-1]
            top = max(z)
            out -= w * (z[y] - top - math.log(sum(math.exp(a - top) for a in z)))
        return out / sum(w for _, _, w in data)
    before, after = loss(train((data, [6, 12, 7, 5], 3, 0))), loss(train((data, [6, 12, 7, 5], 3, 30)))
    assert after < 0.9 * before, f"loss {before:.3f} -> {after:.3f}"
    # The published files: their checksums, and the shapes the manifest names
    manifest = json.loads((PUBLISHED / "cpu_models_279.json").read_text())
    for n, m in manifest["models"].items():
        raw = (PUBLISHED / m["file"]).read_bytes()
        assert hashlib.sha256(raw).hexdigest() == m["sha256"], m["file"]
        parsed = model_file.parse(raw)
        assert name_of(parsed["widths"]) == n and parsed["trained"], m["file"]
    print(f"cpu_model_sizes selftest: ok ({len(manifest['models'])} published models)")


# ---- Main -------------------------------------------------------------------------

def main():
    if sys.argv[1:] == ["selftest"]:
        return selftest()
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("data", type=Path)
    p.add_argument("--out", type=Path)
    p.add_argument("--sizes", nargs="+", default=list(SIZES))
    p.add_argument("--seeds", type=int, default=5)
    p.add_argument("--epochs", type=int, default=60)
    p.add_argument("--v1", type=Path, default=Path(__file__).resolve().parent / "cpu_model_v1.json",
                   help="the 101-parameter model of #81, to compare")
    p.add_argument("--jobs", type=int, default=max(1, multiprocessing.cpu_count() - 1))
    args = p.parse_args()

    scenarios = base.load(args.data)
    sets = {k: [s for s in scenarios if s.kind == k] for k in ("train", "val", "eval")}
    if not all(sets.values()):
        sys.exit("the data need training, validation (val) and evaluation scenarios")
    files = sorted(args.data.glob("*.json"))
    runs = {}
    for f in files:
        runs.setdefault(f.name.split(".")[0], []).append(f)
    print(f"{len(files)} runs of {len(scenarios)} scenarios: "
          + ", ".join(f"{len(v)} {k}" for k, v in sets.items()))
    for sc in scenarios:
        print(f"  {sc.kind:5} {sc.name:13} {len(runs[sc.name])} runs, {len(sc.samples):4} samples, target {sc.target}%")

    grid = [(lo, hi, vh) for hi in (40, 50, 60, 80, 100, 150, 200) for lo in (20, 30, 40, 50, 60, 80, 100, 150)
            for vh in (100, 150, 200, 300, 400) if lo < hi < vh]
    rule = min(grid, key=lambda g: base.mean_regret(sets["train"], lambda: base.Rule(*g)))
    print(f"rule chosen with training: low {rule[0]}, high {rule[1]}, very high {rule[2]} ms")

    v1 = json.loads(args.v1.read_text())["weights"]
    v1_layers = [([v1[j * 6:(j + 1) * 6] for j in range(8)], v1[48:56]),
                 ([v1[56 + o * 8:56 + (o + 1) * 8] for o in range(5)], v1[96:101])]
    fixed = {"normal": base.Normal, f"rule {rule[0]}/{rule[1]}/{rule[2]} ms": lambda: base.Rule(*rule),
             "rule of KOs 20/40/100 ms": lambda: base.Rule(20, 40, 100), "model v1 (#81, 101 parameters)":
             lambda: Net(v1_layers)}
    fixed_scores = {n: (regrets(sets["val"], m), regrets(sets["eval"], m)) for n, m in fixed.items()}

    data = base.dataset(sets["train"])
    seeds = list(range(1, args.seeds + 1))
    shapes = [widths_of(s) for s in args.sizes]
    jobs = [(data, w, seed, args.epochs) for w in shapes for seed in seeds]
    print(f"training {len(jobs)} models on {len(data)} samples, {args.jobs} at a time", flush=True)
    with multiprocessing.Pool(min(len(jobs), args.jobs)) as pool:
        models = pool.map(train, jobs, chunksize=1)
        scores = pool.map(score, [(m, sets["val"], sets["eval"]) for m in models])
    trained = {}
    for (_, w, seed, _), m, (val, ev) in zip(jobs, models, scores):
        trained.setdefault(name_of(w), []).append({"seed": seed, "layers": m, "val": val, "eval": ev})

    # The size whose seeds do best on validation on average, then its best seed
    best_size = min(trained, key=lambda n: statistics.mean(mean(r["val"]) for r in trained[n]))
    best = min(trained[best_size], key=lambda r: mean(r["val"]))

    print(f"\n## Size against quality ({args.seeds} seeds each; mean ± sd (min–max) of the mean regret, 0 is best)\n")
    print("| Policy | Parameters | Validation | Evaluation | Evaluation, seed chosen with validation |")
    print("|---|---|---|---|---|")
    for n, (val, ev) in fixed_scores.items():
        params = "101" if "v1" in n else "-"
        print(f"| {n} | {params} | {mean(val):.3f} | {mean(ev):.3f} | - |")
    for n, rs in trained.items():
        chosen = min(rs, key=lambda r: mean(r["val"]))
        mark = " **(chosen)**" if n == best_size else ""
        print(f"| {n}{mark} | {model_file.param_count([int(v) for v in n.split('-')])} | "
              f"{spread([mean(r['val']) for r in rs])} | {spread([mean(r['eval']) for r in rs])} | "
              f"{mean(chosen['eval']):.3f} (seed {chosen['seed']}) |")

    rule_name = next(n for n in fixed if n.startswith("rule ") and "KOs" not in n)
    cols = {"rule": fixed_scores[rule_name][1], "v1": fixed_scores["model v1 (#81, 101 parameters)"][1],
            f"{best_size} seed {best['seed']}": best["eval"]}
    print(f"\n## Evaluation scenarios: regret of the rule, of v1 and of the chosen model\n")
    print("| Scenario | Target | " + " | ".join(cols) + " |")
    print("|---|---|" + "---|" * len(cols))
    for sc in sets["eval"]:
        print(f"| {sc.name} | {sc.target}% | " + " | ".join(f"{c[sc.name]:.2f}" for c in cols.values()) + " |")
    wins = sum(best["eval"][s.name] < cols["rule"][s.name] - 1e-9 for s in sets["eval"])
    losses = sum(best["eval"][s.name] > cols["rule"][s.name] + 1e-9 for s in sets["eval"])
    diff = [best["eval"][s.name] - cols["rule"][s.name] for s in sets["eval"]]
    low, high = paired_interval(diff)
    print(f"\nchosen model against the rule: better in {wins}, worse in {losses} of {len(diff)} evaluation "
          f"scenarios; mean {mean(best['eval']):.3f} against {mean(cols['rule']):.3f}, difference "
          f"{statistics.mean(diff):+.3f}, 95% bootstrap interval over scenarios {low:+.3f} to {high:+.3f}")

    if args.out:
        args.out.mkdir(parents=True, exist_ok=True)
        manifest = {
            "issue": 279, "tool": "tools/cpu_model_sizes.py", "python": sys.version.split()[0],
            "epochs": args.epochs, "seeds": seeds, "rate": RATE, "decay": DECAY, "batch": BATCH,
            "frame_slack": base.FRAME_SLACK, "min_progress": base.MIN_PROGRESS, "replay_seeds": SIM_SEEDS,
            "rule_ms": rule, "chosen": {"size": best_size, "seed": best["seed"]},
            "data": {f.name: hashlib.sha256(f.read_bytes()).hexdigest() for f in files},
            "scenarios": {s.name: {"set": s.kind, "target": s.target} for s in scenarios},
            "fixed": {n: {"val": mean(v), "eval": mean(e)} for n, (v, e) in fixed_scores.items()},
            "models": {}}
        for n, rs in trained.items():
            chosen = min(rs, key=lambda r: mean(r["val"]))
            path = args.out / f"cpu_model_{n}.mdl"
            path.write_bytes(model_file.pack(chosen["layers"], [ref.f32(v) for v in ref.MEAN],
                                             [ref.f32(v) for v in ref.SCALE], model_version=279, trained=True))
            manifest["models"][n] = {
                "file": path.name, "sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "seed": chosen["seed"],
                "per_seed": {r["seed"]: {"val": mean(r["val"]), "eval": mean(r["eval"])} for r in rs},
                "eval_by_scenario": chosen["eval"]}
        (args.out / "cpu_models_279.json").write_text(json.dumps(manifest, indent=1) + "\n")


if __name__ == "__main__":
    main()
