#!/usr/bin/env python3
"""The independent reference of the training inside KOs (#476,
kernel/docs/cpu_learn.md). Plain Python, no libraries.

From the experiences on disk (#474), labelled with the learning signal
(#475, cpu_learning_signal.label_records), it trains the 6-8-5 model the way
kernel/src/process/cpu_learn.cpp does, and must give the same weights.

usage:
  cpu_learn.py train SOURCE [--seed N]      SOURCE: a directory or a disk image
  cpu_learn.py synth DIR [--seed N]          writes made-up experiences
  cpu_learn.py compare HOST_TEST             C++ and Python on the same data
  cpu_learn.py selftest
"""
import argparse
import json
import math
import random
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_experience as X  # noqa: E402
import cpu_learning_signal as S  # noqa: E402

# Decided before measuring (cpu_learn.hpp)
WINDOW = 2048
MIN_ROWS = 256
MIN_CLASSES = 2
MAX_BAD_PERCENT = 10
BATCH = 64
EPOCHS = 30
RATE = 0.01
DECAY = 1e-4
BETA1, BETA2, EPSILON = 0.9, 0.999, 1e-8
MEAN = (50.0, 1.0, 100.0, 50.0, 30.0, 50.0)
SCALE = (30.0, 1.5, 100.0, 30.0, 30.0, 30.0)
INPUTS, HIDDEN, OUTPUTS = 6, 8, 5
DELTAS = (-10, -5, 0, 5, 10)
B1 = INPUTS * HIDDEN
W2 = B1 + HIDDEN
B2 = W2 + HIDDEN * OUTPUTS
PARAMS = B2 + OUTPUTS
TOLERANCE = 1e-6          # on each FP32 weight, C++ against Python
LN2_HI, LN2_LO = 6.93147180369123816490e-01, 1.90821492927058770002e-10   # Cody and Waite
LOG2E = 1.4426950408889634


def f32(x):
    return struct.unpack("<f", struct.pack("<f", x))[0]


def exp_neg(x):
    """e^x for x <= 0, the same operations as cpu_learn.cpp's ExpNeg"""
    x = min(x, 0.0)
    if x < -708.0:
        return 0.0
    k = int(x * LOG2E - 0.5)
    if k < -1022:
        return 0.0
    r = (x - k * LN2_HI) - k * LN2_LO
    s = 1.0
    for i in range(13, 0, -1):
        s = 1.0 + s * r / i
    return s * 2.0 ** k


def features(e):
    """cpumodel::Features on a record, in FP32 as the C++ computes it; None: incomplete"""
    if (e["cpus"] == 0 or e["cpu_permille"] == X.NONE16 or e["background_permille"] == X.NONE16
            or e["ram_total_kib"] == 0 or e["ram_free_kib"] > e["ram_total_kib"]
            or not 0 <= e["quota_permille"] <= 1000):
        return None
    frame = 0.0 if e["frame_us"] == X.NONE32 else 1000.0 if e["frame_us"] >= 1000000 else \
        f32(f32(e["frame_us"]) / 1000.0)
    return [f32(f32(e["cpu_permille"]) / 10.0), f32(f32(e["ready_tasks"]) / f32(e["cpus"])), frame,
            f32(f32(f32(e["ram_free_kib"]) * 100.0) / f32(e["ram_total_kib"])),
            f32(f32(e["background_permille"]) / 10.0), f32(f32(e["quota_permille"]) / 10.0)]


def newest(records):
    """The records numbered within the newest WINDOW, as ReadNewest keeps them"""
    if not records:
        return []
    top = records[-1]["number"]
    out, prev = [], 0
    for e in records:
        if e["number"] > prev and e["number"] + WINDOW > top:
            out.append(e)
            prev = e["number"]
    return out[-WINDOW:]


def build(records, bad):
    """(status, rows, stats). A row: (features, label index, weight)"""
    stats = {"records": len(records), "bad": bad, "loads": 0, "labelled": 0, "rows": 0, "classes": 0,
             "by_label": [0] * OUTPUTS}
    if bad * 100 > (len(records) + bad) * MAX_BAD_PERCENT:
        return "bad-data", [], stats
    groups = S.loads(records)
    stats["loads"] = len(groups)
    load_of = {id(e): load for load, group in enumerate(groups) for e in group}
    rows = []
    for e, label in S.label_records(records):
        if label is None:
            continue
        stats["labelled"] += 1
        f = features(e)
        if f is None or not all(math.isfinite(v) for v in f):
            continue
        rows.append([f, DELTAS.index(label), load_of[id(e)]])
    per_load = {}
    for r in rows:
        per_load[r[2]] = per_load.get(r[2], 0) + 1
        stats["by_label"][r[1]] += 1
    stats["rows"] = len(rows)
    stats["classes"] = sum(1 for n in stats["by_label"] if n)
    if len(rows) < MIN_ROWS or stats["classes"] < MIN_CLASSES:
        return "no-data", rows, stats
    share = [0.0] * OUTPUTS
    for r in rows:
        r[2] = 1.0 / per_load[r[2]]
        share[r[1]] += r[2]
    for r in rows:
        r[2] = r[2] / math.sqrt(share[r[1]])
    return "ok", rows, stats


class Xorshift:
    def __init__(self, seed):
        self.s = seed or 1

    def next(self):
        s = self.s
        s ^= (s << 13) & 0xFFFFFFFF
        s ^= s >> 17
        s ^= (s << 5) & 0xFFFFFFFF
        self.s = s
        return s


def train(rows, seed):
    """The weights (101 doubles), or None if one became NaN or infinite"""
    rng = Xorshift(seed)
    n = len(rows)
    a1, a2 = math.sqrt(6.0 / INPUTS), math.sqrt(3.0 / HIDDEN)
    p = []
    for k in range(PARAMS):
        if k < B1 or W2 <= k < B2:
            u = (rng.next() >> 8) / 16777216.0
            p.append((2.0 * u - 1.0) * (a1 if k < B1 else a2))
        else:
            p.append(0.1 if k < W2 else 0.0)
    m, v = [0.0] * PARAMS, [0.0] * PARAMS
    order = list(range(n))

    def shuffle():
        for i in range(n, 1, -1):
            j = rng.next() % i
            order[i - 1], order[j] = order[j], order[i - 1]

    shuffle()
    b1t = b2t = 1.0
    for epoch in range(EPOCHS):
        lr = RATE * (1.0 - epoch / EPOCHS)
        for at in range(0, n, BATCH):
            batch = [rows[i] for i in order[at:at + BATCH]]
            total = 0.0
            for r in batch:
                total += r[2]
            g = [0.0] * PARAMS
            for f, y, weight in batch:
                x = [(f[i] - MEAN[i]) / SCALE[i] for i in range(INPUTS)]
                h = []
                for j in range(HIDDEN):
                    a = p[B1 + j]
                    for i in range(INPUTS):
                        a += p[j * INPUTS + i] * x[i]
                    h.append(a if a > 0 else 0.0)
                z = []
                for o in range(OUTPUTS):
                    a = p[B2 + o]
                    for j in range(HIDDEN):
                        a += p[W2 + o * HIDDEN + j] * h[j]
                    z.append(a)
                top = z[0]
                for a in z[1:]:
                    if a > top:
                        top = a
                e = [exp_neg(a - top) for a in z]
                s = 0.0
                for a in e:
                    s += a
                d = [(e[o] / s - (1.0 if o == y else 0.0)) * weight / total for o in range(OUTPUTS)]
                for o in range(OUTPUTS):
                    g[B2 + o] += d[o]
                    for j in range(HIDDEN):
                        g[W2 + o * HIDDEN + j] += d[o] * h[j]
                for j in range(HIDDEN):
                    if h[j] <= 0:
                        continue
                    back = 0.0
                    for o in range(OUTPUTS):
                        back += d[o] * p[W2 + o * HIDDEN + j]
                    g[B1 + j] += back
                    for i in range(INPUTS):
                        g[j * INPUTS + i] += back * x[i]
            b1t *= BETA1
            b2t *= BETA2
            c1, c2 = 1.0 - b1t, 1.0 - b2t
            for k in range(PARAMS):
                m[k] = BETA1 * m[k] + (1.0 - BETA1) * g[k]
                v[k] = BETA2 * v[k] + (1.0 - BETA2) * g[k] * g[k]
                p[k] -= lr * (m[k] / c1 / (math.sqrt(v[k] / c2) + EPSILON) + DECAY * p[k])
                if not math.isfinite(p[k]):
                    return None
        if epoch + 1 < EPOCHS:
            shuffle()
    return p


def run(source, seed):
    records, bad = X.read_segments(source)
    records = newest(records)
    status, rows, stats = build(records, bad)
    out = {"status": status, **stats}
    if status == "ok":
        p = train(rows, seed)
        if p is None:
            out["status"] = "not-finite"
        else:
            out["status"] = "done"
            out["weights"] = [f32(a) for a in p]
    return out


# ---- Made-up experiences, for the tests -------------------------------------------

def synth(folder, seed, loads=6, per_load=300, damage=0):
    """Loads of a program whose frame time falls with the quota, the rule and
    tries moving the quota by 5 points, as KOs learning would record them"""
    rng = random.Random(seed)
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    number, records = 0, []
    for load in range(loads):
        boot = load // 2 + 1
        draws = load % 3 != 2
        slow, fast = rng.uniform(60000, 200000), rng.uniform(20000, 50000)
        ready = rng.randint(1, 6)
        quota = 1000
        steps = []
        for i in range(per_load):
            if i % 7 == 0 and rng.random() < 0.6:
                quota = max(200, min(1000, quota + rng.choice((-50, -50, -100, 50, 50, 100))))
            steps.append(quota)
        for i, q in enumerate(steps):
            number += 1
            frame = X.NONE32 if not draws else int(fast + (slow - fast) * (q - 200) / 800 * rng.uniform(0.9, 1.1))
            nxt = steps[min(i + 6, len(steps) - 1)]
            units = int(q * rng.uniform(0.9, 1.1))
            records.append(dict(number=number, boot=boot, seq=i + 1, cpus=2, charge=1, rule_pp=0, model_pp=-128,
                                cpu_permille=rng.randint(300, 1000), background_permille=rng.randint(100, 700),
                                quota_permille=q, ready_tasks=ready + rng.randint(0, 1), frame_us=frame,
                                ram_free_kib=rng.randint(50000, 120000), ram_total_kib=131072,
                                background_units=units, frames=0 if not draws else rng.randint(5, 30),
                                windows=5, frame_windows=5 if draws else 0,
                                mean_frame_us=frame, background_units_sum=units * 5,
                                quota_end_permille=nxt, flags=0))
    data = b"".join(X.encode(e) for e in records)
    if damage:
        data = bytearray(data)
        for k in rng.sample(range(len(records)), damage):
            data[k * X.RECORD + 20] ^= 0xFF
        data = bytes(data)
    per_segment = 2048 * X.RECORD
    for s in range(0, len(data), per_segment):
        (folder / f"exp{s // per_segment:02d}.bin").write_bytes(data[s:s + per_segment])
    return len(records)


def compare(host_test):
    """The C++ trainer (the host test's --train mode) against this one"""
    problems = []
    with tempfile.TemporaryDirectory(prefix="kos-learn-") as tmp:
        cases = [("loads", dict(seed=1)), ("more", dict(seed=2, loads=8, per_load=400)),
                 ("few", dict(seed=3, loads=1, per_load=120)), ("damaged", dict(seed=4, damage=400))]
        for name, kw in cases:
            folder = Path(tmp) / name
            synth(folder, **kw)
            py = run(folder, 476)
            got = subprocess.run([host_test, "--train", str(folder), "476"], capture_output=True, text=True, check=True)
            cc = json.loads(got.stdout)
            for k in ("status", "records", "bad", "loads", "labelled", "rows", "classes", "by_label"):
                if py[k] != cc[k]:
                    problems.append(f"{name}: {k} {cc[k]} in C++, {py[k]} in Python")
            if py.get("weights") or cc.get("weights"):
                a, b = py.get("weights") or [], cc.get("weights") or []
                worst = max((abs(x - y) for x, y in zip(a, b)), default=math.inf) if len(a) == len(b) else math.inf
                if worst > TOLERANCE:
                    problems.append(f"{name}: weights differ by {worst}")
                print(f"{name}: {py['status']}, {py['rows']} rows in {py['loads']} loads, "
                      f"labels {py['by_label']}, largest difference {worst:.2e}")
            else:
                print(f"{name}: {py['status']} ({py['rows']} rows, {py['bad']} damaged), the same in C++")
    for p in problems:
        print("FAIL:", p)
    print("cpu_learn.py compare: " + ("FAIL" if problems else "ok"))
    return 1 if problems else 0


def selftest():
    for x in (0.0, -1e-9, -0.5, -1.0, -3.7, -20.0, -100.0, -700.0):
        assert abs(exp_neg(x) - math.exp(x)) <= 1e-15 * max(1.0, math.exp(x)) * 4, (x, exp_neg(x), math.exp(x))
    assert exp_neg(-800.0) == 0.0 and exp_neg(1.0) == 1.0
    r = Xorshift(1)
    assert [r.next() for _ in range(3)] == [270369, 67634689, 2647435461]
    with tempfile.TemporaryDirectory(prefix="kos-learn-") as tmp:
        synth(tmp, 1)
        out = run(tmp, 476)
        assert out["status"] == "done" and len(out["weights"]) == PARAMS, out
        assert all(math.isfinite(w) for w in out["weights"])
    print("cpu_learn.py selftest: ok")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=("train", "synth", "compare", "selftest"))
    ap.add_argument("path", nargs="?")
    ap.add_argument("--seed", type=int, default=476)
    args = ap.parse_args()
    if args.command == "selftest":
        selftest()
    elif args.command == "compare":
        return compare(args.path)
    elif args.command == "synth":
        print(synth(args.path, args.seed), "records")
    else:
        print(json.dumps(run(args.path, args.seed), indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
