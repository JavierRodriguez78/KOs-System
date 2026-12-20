#!/usr/bin/env python3
"""The adaptive CPU service in QEMU (#82, kernel/docs/cpu_adaptive.md).

First boot, with service.cpuadapt=off in /etc/services.cfg and the mouse
moving all along: the service is off. Under a background load it measures the
input latency without the service, twice with it, and without it again, so that
neither is always measured later. It checks the records
against the telemetry samples they came from, the model's proposals against
the Python reference, a missing and an invalid model, that the trace is
bounded, that stopping and starting work, and that the background quota
was never touched. Second boot, with the default configuration: the service
is running before anybody logs in, with the test model.

usage: cpu_adaptive_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_ref as ref  # noqa: E402
from cpu_telemetry_test import Desktop, parse, wait  # noqa: E402

STATUS = r"cpuadapt: result=\S+ .*max_cost_us=\d+"
QUOTA = r"cpuquota: result=\S+ enabled=\d .*"


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


def p95(samples):
    vals = [s["p95_us"] for s in samples if s["complete"] and s["p95_us"] is not None]
    return statistics.median(vals) if vals else 0


class Session:
    def __init__(self, desktop):
        self.d = desktop

    def status(self, args="", settle=1.0):
        return fields(self.d.command(f"cpuadapt {args}".strip(), STATUS, settle))

    def until(self, check, what, tries=8):
        """Asks for the status until `check` likes it"""
        for _ in range(tries):
            s = self.status()
            if check(s):
                return s
        raise RuntimeError(f"cpuadapt never got to: {what}: {s}")

    def printed(self, command, prefix, n):
        """Types a command that prints n lines, and returns them. Under load
        keys typed while the terminal is still drawing can be lost: if
        nothing came out, it types it again."""
        def lines():             # whole ones: the last may still be arriving
            return [l[len(prefix):] for l in self.d.log().split("\n")[:-1] if l.startswith(prefix)]
        for _ in range(3):
            time.sleep(2)
            before = len(lines())
            self.d.typ(command)
            try:
                wait(lambda: len(lines()) > before, command, 15)
            except RuntimeError:
                self.d.key("ret")
                continue
            wait(lambda: len(lines()) >= before + n, command, 40)
            self.status()        # it answers once the command has ended
            return lines()[before:]
        raise RuntimeError(f"no output from {command!r}")

    def records(self, n, expected=None):
        return [fields(l) for l in self.printed(f"cpuadapt log {n}", "cpuadapt-log: ", expected or n)]

    def samples(self, n):
        return parse(self.printed(f"cpustat {n}", "cpustat: ", n))


def run(iso, seed, work, cpus):
    out = {}
    with Desktop(iso, seed, work, cpus) as d:
        s = Session(d)
        d.start_mouse()
        out["disabled"] = s.status()
        d.command(f"cpuload {cpus} 500", r"cpuload: \d+ background .*")
        time.sleep(9)                    # whole windows under load, with no typing in them
        out["load_off"] = s.samples(8)

        out["on"] = s.status("on")
        steps = int(out["on"]["steps"])
        s.until(lambda f: int(f["steps"]) >= steps + 9, "nine steps")
        time.sleep(9)
        out["load_on"] = s.samples(8)
        out["rule_only"] = s.records(24)    # enough to reach back to those samples
        time.sleep(9)
        out["load_on_2"] = s.samples(8)
        s.status("off")
        s.until(lambda f: f["running"] == "0", "stopped")
        time.sleep(9)
        out["load_off_2"] = s.samples(8)
        s.status("on")
        s.until(lambda f: f["running"] == "1", "running again")

        steps = int(s.status("model test")["steps"])
        out["with_model"] = s.until(lambda f: f["model"] == "ok" and int(f["steps"]) >= steps + 9, "nine steps with a model")
        out["model"] = s.records(6)
        steps = int(s.status("model bad")["steps"])
        s.until(lambda f: f["model"] == "not-finite" and int(f["steps"]) >= steps + 4, "steps with an invalid model")
        out["bad"] = s.records(2)
        s.status("model none")
        out["none"] = s.until(lambda f: f["model"] == "no-model", "no model")

        # More records than the trace keeps
        s.until(lambda f: int(f["steps"]) >= 66, "66 steps", 40)
        out["all"] = s.records(99, 64)

        s.status("off")
        out["stopped"] = s.until(lambda f: f["running"] == "0", "stopped")
        time.sleep(3)
        out["still_stopped"] = s.status()
        out["again"] = s.status("on")
        out["running_again"] = s.until(lambda f: int(f["steps"]) > int(out["still_stopped"]["steps"]), "steps again")
        out["quota"] = fields(d.command("cpuquota", QUOTA))
        out["boot_log"] = d.log()
    return out


def disabled_seed(seed, work):
    """A copy of the disk with the service off in /etc/services.cfg"""
    disk, cfg = work / "disabled.img", work / "services.cfg"
    shutil.copyfile(seed, disk)
    subprocess.run(["mcopy", "-n", "-o", "-i", disk, "::/etc/SERVICES.CFG", cfg], check=True)
    text = cfg.read_text()
    if "service.cpuadapt=on" not in text:
        raise RuntimeError("the seed's SERVICES.CFG has no service.cpuadapt=on")
    cfg.write_text(text.replace("service.cpuadapt=on", "service.cpuadapt=off"))
    subprocess.run(["mcopy", "-o", "-i", disk, cfg, "::/etc/SERVICES.CFG"], check=True)
    return disk


def run_default(iso, seed, work, cpus):
    """A boot with the configuration KOs comes with"""
    with Desktop(iso, seed, work, cpus) as d:
        s = Session(d)
        out = {"status": s.status(), "log": d.log()}
        out["records"] = s.records(3)
        s.status("off")
        out["stopped"] = s.until(lambda f: f["running"] == "0", "stopped")
    return out


def number(text):
    return None if text == "-" else float(text)


def check(r, boot, cpus):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    expect(r["disabled"]["on"] == "0" and r["disabled"]["running"] == "0" and r["disabled"]["steps"] == "0",
           f"service.cpuadapt=off: {r['disabled']}")
    expect("CPU adaptive service: observing" not in r["boot_log"].split("BOOT STAGE: Complete")[0],
           "started at boot though configured off")
    expect(r["on"]["result"] == "on" and r["on"]["mode"] == "observe", f"on: {r['on']}")

    # Each record against the cpustat sample it was made from
    by_seq = {s["seq"]: s for s in r["load_on"]}
    same = [x for x in r["rule_only"] if int(x["seq"]) in by_seq]
    expect(len(same) >= 3, f"only {len(same)} records to compare with cpustat")
    for x in same:
        s = by_seq[int(x["seq"])]
        for key in ("cpus", "cpu_pct", "ready", "input", "p95_us", "frames", "frame_us", "ram_free_kib", "ram_total_kib", "bg_pct",
                    "bg_units", "quota"):
            expect(number(x[key]) == s[key], f"seq {x['seq']}: {key} {x[key]}, cpustat {s[key]}")

    records = {tuple(sorted(x.items())): x for g in ("rule_only", "model", "bad", "all") for x in r[g]}.values()
    for x in records:
        tag = f"seq {x['seq']}"
        usable = x["sample"] == "ok"
        expect(x["sample"] != "stale", f"{tag}: stale, though the sampler is running")
        expect((x["rule"] != "-") == usable, f"{tag}: sample {x['sample']}, rule {x['rule']}")
        expect(usable or x["model"] == "-", f"{tag}: the model proposed without a usable sample")
        expect(x["rule_outcome"] in ("none", "observed", "dropped") and x["model_outcome"] != "applied",
               f"{tag}: outcomes {x['rule_outcome']} / {x['model_outcome']}")
        expect(int(x["age_ms"]) <= 1500 or not usable, f"{tag}: used a sample {x['age_ms']} ms old")
        expect(x["quota"] == "100.0", f"{tag}: quota {x['quota']}")
    for x in r["rule_only"]:
        expect(x["model"] == "-" and x["model_status"] == "no-model", f"proposal without a model: {x}")
    for x in r["bad"]:
        expect(x["model"] == "-" and x["model_status"] == "not-finite", f"proposal with an invalid model: {x}")

    # The test model against the Python reference, from the recorded inputs
    weights, compared = ref.test_weights(), 0
    for x in r["model"]:
        if x["sample"] != "ok":
            continue
        frame = 0.0 if x["frame_us"] == "-" else min(1000.0, int(x["frame_us"]) / 1000)
        inputs = (float(x["cpu_pct"]), int(x["ready"]) / int(x["cpus"]), frame,
                  int(x["ram_free_kib"]) * 100 / int(x["ram_total_kib"]), float(x["bg_pct"]), float(x["quota"]))
        _, action, margin = ref.infer(weights, inputs)
        expect(x["trained"] == "0" and x["model_status"] == "ok", f"test model: {x}")
        if margin > 1e-3:
            compared += 1
            expect(int(x["model"]) == ref.DELTAS[action], f"seq {x['seq']}: KOs {x['model']}, reference {ref.DELTAS[action]}")
    expect(compared >= 3, f"only {compared} model proposals to compare")

    seqs = [int(x["seq"]) for x in r["all"]]
    expect(len(seqs) == 64, f"cpuadapt log 99 printed {len(seqs)} records, expected 64")
    expect(seqs == sorted(set(seqs)), "records repeated or out of order")
    expect(r["still_stopped"]["steps"] == r["stopped"]["steps"] and r["still_stopped"]["on"] == "0",
           f"steps after stopping: {r['stopped']['steps']} -> {r['still_stopped']['steps']}")
    expect(r["again"]["on"] == "1", f"on again: {r['again']}")
    final = r["running_again"]
    expect(final["over_budget_stop"] == "0" and int(final["mean_cost_us"]) < 500, f"cost: {final}")
    q = r["quota"]
    expect((q["enabled"], q["quota_pct"], q["accepted"], q["rejected"], q["expired"]) == ("0", "100.0", "0", "0", "0"),
           f"the quota was touched: {q}")
    off, on = p95(r["load_off"] + r["load_off_2"]), p95(r["load_on"] + r["load_on_2"])
    expect(on <= off * 1.5 + 10000, f"input p95 {off} us without the service, {on} us with it")

    s, before_login = boot["status"], boot["log"].split("BOOT STAGE: Complete")[0]
    expect(s["on"] == "1" and s["running"] == "1" and int(s["steps"]) >= 5, f"not on by default: {s}")
    expect(s["model"] == "ok" and any(x["model"] != "-" for x in boot["records"]),
           f"no model at boot: {s}, {boot['records']}")
    expect("CPU adaptive service: observing" in before_login, "not started at boot by default")

    print(f"input p95 under load (ms): {off / 1000:.1f} without the service, {on / 1000:.1f} with it")
    print(f"cost per step (us): mean {final['mean_cost_us']}, max {final['max_cost_us']}; steps {final['steps']}, "
          f"incomplete {final['incomplete']}, over budget {final['over_budget']}")
    print(f"rule: lower {final['rule_lower']}, raise {final['rule_raise']}, keep {final['rule_keep']}; "
          f"model proposals equal to the reference: {compared}")
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--cpus", type=int, default=int(os.environ.get("KOS_QEMU_CPUS", "2")))
    p.add_argument("--json", type=Path)
    args = p.parse_args()
    iso, seed = args.iso.resolve(), args.seed.resolve()
    with tempfile.TemporaryDirectory(prefix="kos-adaptive-") as a, tempfile.TemporaryDirectory(prefix="kos-adaptive-") as b:
        r = run(iso, disabled_seed(seed, Path(a)), Path(a), args.cpus)
        boot = run_default(iso, seed, Path(b), args.cpus)
    if args.json:
        args.json.write_text(json.dumps({"run": r, "default": boot}, indent=2))
    problems = check(r, boot, args.cpus)
    for line in problems:
        print("FAIL:", line)
    print(f"CPU adaptive service: {'FAIL' if problems else 'PASS'} ({args.cpus} vCPU)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
