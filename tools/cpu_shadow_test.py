#!/usr/bin/env python3
"""The shadow evaluation (#478, kernel/docs/cpu_shadow.md), in QEMU.

One boot, learning (the default), on a disk with made-up experiences:

1. With the test weights there is nothing to evaluate, and `cpuadapt active
   model` is refused.
2. `cpuadapt train` makes learned weights; they start in shadow.
3. After two minutes of records, `cpuadapt shadow` judges them on the records
   written since they came: a verdict with at least 120 records, logged, and
   the rule still in charge (one evaluation never hands the quota over).
4. `cpuadapt active model` hands the quota to them (logged), and `cpuadapt
   observe` brings it back to 100% at once.
5. With the model in charge again, other weights (`cpuadapt model test`) make
   the service give the quota back to the rule by itself, logged.

The rest (a worse model never takes the quota, a better one takes it after the
period, one that gets worse loses it, no flapping) is in the host tests,
kernel/tests/telemetry/test_cpu_shadow.cpp.

usage: cpu_shadow_test.py ISO SEED [--cpus N] [--json FILE] [--keep DIR]
"""
import argparse
import json
from pathlib import Path
import re
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_learn as L  # noqa: E402
from cpu_experience_test import Boot  # noqa: E402
from cpu_learn_train_test import disk_with  # noqa: E402
from cpu_telemetry_test import wait  # noqa: E402

STATUS = r"cpuadapt: result=\S+ .*agree=\d+"
QUOTA = r"cpuquota: result=\S+ enabled=\d+ quota_pct=[\d.]+"
EVAL = r"CPU shadow evaluation: [^\n]*"


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


def status(b, args=""):
    return fields(b.command(f"cpuadapt {args}".strip(), STATUS, 1.0))


def quota(b):
    return fields(b.command("cpuquota", QUOTA, 1.0))


def logged(b, text, seconds, at):
    wait(lambda: text in b.log()[at:], text, seconds)


def run(iso, seed, work, cpus):
    folder = work / "exp"
    L.synth(folder, 478)
    disk = disk_with(seed, work, folder)
    r = {}
    run_dir = work / "boot"
    run_dir.mkdir()
    with Boot(iso, disk, run_dir, cpus) as b:
        wait(lambda: "CPU model weights (boot)" in b.log(), "the weights at boot", 120)
        at = len(b.log())
        r["test_shadow"] = status(b, "shadow")
        logged(b, "CPU shadow evaluation: no learned weights", 30, at)
        r["test_active"] = status(b, "active model")

        at = len(b.log())
        status(b, "train")
        logged(b, "CPU model weights (saved)", 900, at)
        r["trained"] = status(b)

        # Records since the weights came: two minutes, and the writer's batches
        verdict = None
        deadline = time.time() + 480
        while time.time() < deadline:
            time.sleep(60)
            at = len(b.log())
            status(b, "shadow")
            logged(b, "CPU shadow evaluation:", 60, at)
            verdict = re.findall(EVAL, b.log()[at:])[0]
            if "waiting" not in verdict:
                break
        r["verdict_line"] = verdict
        r["judged"] = status(b)

        at = len(b.log())
        r["handed"] = status(b, "active model")
        logged(b, "CPU adaptive control: the model takes the quota (asked)", 30, at)
        time.sleep(3)
        r["in_charge"] = status(b)
        r["quota_in_charge"] = quota(b)
        r["observe"] = status(b, "observe")
        r["quota_observe"] = quota(b)

        status(b, "learn")
        time.sleep(2)
        r["handed_again"] = status(b, "active model")
        at = len(b.log())
        status(b, "model test")
        logged(b, "CPU adaptive control: the rule takes the quota back: new-weights", 30, at)
        time.sleep(2)
        r["fallback"] = status(b)
        r["log"] = re.findall(r"CPU (?:adaptive control|shadow evaluation|model weights)[^\n]*", b.log())
        b.cut()
    return r


def check(r):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    t = r["test_active"]
    expect(t["mode"] == "learn" and t["weights"] == "test", f"with the test weights: {t}")
    s = r["trained"]
    expect(s["weights"] == "learned" and s["shadow"] == "none" and s["mode"] == "learn", f"after training: {s}")
    j = r["judged"]
    line = r["verdict_line"] or ""
    expect(any(v in line for v in ("win", "tie", "loss")), f"no verdict: {line}")
    expect(int(j["scored"]) >= 120 and j["shadow"] in ("win", "tie", "loss") and j["evaluations"] == "1",
           f"the evaluation: {j}")
    expect(j["mode"] == "learn" and j["takes"] == "0", f"one evaluation handed the quota over: {j}")
    expect(int(j["rule_err"]) <= 4000 and int(j["model_err"]) <= 4000, f"errors out of range: {j}")
    c = r["in_charge"]
    expect(c["mode"] == "model" and c["weights"] == "learned", f"active model: {c}")
    o = r["observe"]
    q = r["quota_observe"]
    expect(o["mode"] == "observe" and q["enabled"] == "0" and q["quota_pct"] == "100.0", f"observe: {o['mode']} {q}")
    h = r["handed_again"]
    expect(h["mode"] == "model", f"active model again: {h['mode']}")
    f = r["fallback"]
    expect(f["mode"] == "learn" and f["weights"] == "test" and f["control_why"] == "new-weights",
           f"other weights in charge: {f}")
    for line in r["log"]:
        print(line)
    print(f"evaluation: scored={j['scored']} rule_err={j['rule_err']} model_err={j['model_err']} "
          f"agree={j['agree']} verdict={j['shadow']} wins={j['wins']}")
    print(f"quota with the model in charge: {r['quota_in_charge']}; after observe: {q}")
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
        with tempfile.TemporaryDirectory(prefix="kos-shadow-test-") as work:
            r = run(args.iso, args.seed, Path(work), args.cpus)
    if args.json:
        args.json.write_text(json.dumps(r, indent=1) + "\n")
    problems = check(r)
    for p in problems:
        print("FAIL:", p)
    print("cpu shadow evaluation: " + ("FAIL" if problems else "PASS"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
