#!/usr/bin/env python3
"""Training the CPU model inside KOs (#476, kernel/docs/cpu_learn.md), in QEMU.

Made-up experiences (cpu_learn.py synth) are put on the disk where the store
keeps them. KOs boots to the desktop, and `cpuadapt train` starts a run. The
test checks that:

- the kernel reads and labels them as tools/cpu_learn.py does: the same rows,
  loads and labels, plus this boot's own records written before the run;
- it ends with a candidate of plausible accuracy, close to Python's (the exact
  weights are checked on the host, by cpu_learn.py compare);
- the budgets hold: a batch, and its CPU time in any minute;
- the desktop's input latency while it trains is not measurably worse than
  before;
- `cpuadapt train stop` ends a run between two batches, and the candidate it
  had stays.

usage: cpu_learn_train_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_learn as L  # noqa: E402
import cpu_model_collect as C  # noqa: E402
import cpu_model_ref as ref  # noqa: E402
from cpu_adaptive_test import fields  # noqa: E402

wait = C.T.wait
MAX_BATCH_US = 50000          # a batch, wall time in QEMU
MINUTE_CPU_MS = 3000          # kCpuPerMinuteUs
LATENCY_SLACK = 1.5           # p95 input latency while training, against before
STATUS = r"cpuadapt: result=\S+ .*train_waits=\d+"     # the whole line, with the trainer's state


class Session:
    def __init__(self, d):
        self.d = d

    def status(self, args=""):
        return fields(self.d.command(f"cpuadapt {args}".strip(), STATUS, 1.0))


def disk_with(seed, work, folder):
    out = work / "seed.img"
    shutil.copyfile(seed, out)
    env = dict(os.environ, MTOOLS_NO_VFAT="1")
    for d in ("::/var", "::/var/lib", "::/var/lib/cpuadapt"):
        subprocess.run(["mmd", "-i", str(out), d], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    files = sorted(str(p) for p in folder.glob("exp*.bin"))
    subprocess.run(["mcopy", "-o", "-i", str(out), *files, "::/var/lib/cpuadapt/"], check=True, env=env)
    return out


def accuracy(weights, rows):
    p = weights
    model = ([p[j * 6:(j + 1) * 6] for j in range(8)], p[48:56], [p[56 + o * 8:56 + (o + 1) * 8] for o in range(5)], p[96:])
    return sum(ref.infer(model, f)[1] == y for f, y, _ in rows) / len(rows)


def p95s(samples):
    return [x["p95_us"] for x in samples if x.get("p95_us") is not None]


def run(iso, seed, work, cpus):
    out = {}
    folder = work / "exp"
    L.synth(folder, 476)
    py = L.run(folder, 476)
    records, bad = L.X.read_segments(folder)
    _, rows, _ = L.build(L.newest(records), bad)
    out["python"] = {k: v for k, v in py.items() if k != "weights"}
    out["python_accuracy"] = accuracy(py["weights"], rows)
    image = disk_with(seed, work, folder)
    with C.Desktop(iso, image, work, cpus, mode="learn") as d:
        s = Session(d)
        d.command("cpustat record 600", r"cpustat-stream: .*")
        d.start_mouse()                      # the input whose latency is measured
        before = len(d.stat_lines())
        time.sleep(25)
        out["before"] = d.stats(before)
        during = len(d.stat_lines())
        at = len(d.log())
        out["asked"] = s.status("train")
        wait(lambda: "CPU model training: candidate" in d.log()[at:] or "CPU model training: a weight" in d.log()[at:],
             "a candidate", 600)
        out["during"] = d.stats(during)
        d.command("cpustat record 0", r"cpustat-stream: 0 s")
        out["done"] = s.status()
        # Stopped halfway: the candidate stays
        s.status("train")
        wait(lambda: s.status()["train"] == "training", "a second run", 120)
        out["stopped"] = s.status("train stop")
        wait(lambda: s.status()["train"] == "idle", "the run stopped", 60)
        out["after_stop"] = s.status()
    return out


def check(r):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    py, done = r["python"], r["done"]
    expect(r["asked"]["result"] == "train", f"cpuadapt train: {r['asked']}")
    expect(done["train"] == "done" and done["candidate"] == "1" and done["train_runs"] == "1", f"no candidate: {done}")
    # The kernel also reads this boot's own records, written before the run (in
    # batches of 32): one more load, of an idle desktop at 100%, labelled keep.
    # The rest must be what Python makes of the same files.
    got = [int(n) for n in done["labels"].split("/")]
    own = int(done["train_rows"]) - py["rows"]
    keep = 2
    expect(own >= 0 and own % 32 == 0 and int(done["train_loads"]) == py["loads"] + (1 if own else 0)
           and got[keep] - py["by_label"][keep] == own
           and all(got[o] == py["by_label"][o] for o in range(5) if o != keep),
           f"the kernel's dataset {done['train_rows']} rows, {done['train_loads']} loads, {done['labels']}; "
           f"Python's {py['rows']}, {py['loads']}, {py['by_label']}")
    # Not the same rows, and x87 against SSE: near, not equal (cpu_learn.py compare checks the weights)
    acc = float(done["accuracy"]) / 100
    expect(abs(acc - r["python_accuracy"]) <= 0.05, f"accuracy {acc:.3f} in KOs, {r['python_accuracy']:.3f} in Python")
    expect(int(done["max_batch_us"]) <= MAX_BATCH_US, f"a batch took {done['max_batch_us']} us")
    expect(int(done["minute_cpu_ms"]) <= MINUTE_CPU_MS + 100, f"{done['minute_cpu_ms']} ms of CPU in a minute")
    before, during = p95s(r["before"]), p95s(r["during"])
    expect(len(before) >= 10 and len(during) >= 10, f"too few latencies: {len(before)}, {len(during)}")
    if before and during:
        b, d = statistics.median(before), statistics.median(during)
        expect(d <= b * LATENCY_SLACK + 5000, f"input p95 {d / 1000:.1f} ms while training, {b / 1000:.1f} ms before")
        print(f"input p95, median: {b / 1000:.1f} ms before, {d / 1000:.1f} ms while training")
    expect(r["stopped"]["result"] == "train-stop", f"train stop: {r['stopped']}")
    a = r["after_stop"]
    expect(a["train"] == "idle" and a["candidate"] == "1" and a["train_runs"] == "1", f"after stop: {a}")
    print(f"dataset: {done['train_rows']} rows, {done['train_loads']} loads, labels {done['labels']} "
          f"(Python: {py['rows']} rows, {py['loads']} loads, {py['by_label']}; this boot's own: {own})")
    print(f"candidate: accuracy {acc:.3f} (Python {r['python_accuracy']:.3f}), {done['batches']} batches, "
          f"max batch {int(done['max_batch_us']) / 1000:.1f} ms, {done['minute_cpu_ms']} ms CPU in the last minute, "
          f"{done['train_waits']} waits")
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("iso", type=Path)
    ap.add_argument("seed", type=Path)
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--keep", type=Path)
    args = ap.parse_args()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=True)
        r = run(args.iso, args.seed, args.keep, args.cpus)
    else:
        with tempfile.TemporaryDirectory(prefix="kos-train-test-") as work:
            r = run(args.iso, args.seed, Path(work), args.cpus)
    if args.json:
        args.json.write_text(json.dumps(r, indent=1) + "\n")
    problems = check(r)
    for p in problems:
        print("FAIL:", p)
    print("cpu model training in KOs: " + ("FAIL" if problems else "PASS"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
