#!/usr/bin/env python3
"""The learning series under long real use (#480, kernel/docs/cpu_soak.md).

Boots KOs in QEMU again and again on one disk that is kept, learning (the
default), with no made-up data: the experiences, the training, the weights and
the shadow evaluation all come from what happens in these boots.

Each boot logs in and, until its time is up, mixes activities picked at random
from a fixed seed: cube3d drawing (two sizes, on the CPU) with or without a
background load (`cpuload`), the load alone, and rests in which the trainer may
run. The mouse moves all along, and `cpustat record` keeps the telemetry on the
serial line. Between activities `cpuadapt` is read in the terminal.

Each boot ends with a power cut (QEMU killed), during a training run when one
is going on, or with `shutdown --confirm`. Between boots the disk is read on the
host: the experiences (tools/cpu_experience.py) and the weights
(tools/cpu_weights.py).

Then, with --compare MINUTES, the desktop is measured on copies of the final
disk with the same work (cube3d and a background load, the mouse moving): with
the rule alone (`cpuadapt active rule`) and learning.

Everything stays in OUT: the disk, each boot's serial log, the status lines
read (polls.jsonl) and report.json. A run stopped halfway goes on where it was
with the same OUT.

usage: cpu_soak.py ISO SEED OUT [--hours H] [--boot-minutes M] [--cpus N]
                   [--compare MINUTES] [--rng N] [--report]
"""
import argparse
import json
from pathlib import Path
import os
import random
import re
import shutil
import statistics
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_experience as X  # noqa: E402
import cpu_learning_signal as S  # noqa: E402
import cpu_model_collect as C  # noqa: E402
import cpu_weights as W  # noqa: E402
from cpu_experience_test import Boot  # noqa: E402

wait = C.T.wait
STATUS = r"cpuadapt: result=\S+ .*agree=\d+"
EVENTS = r"CPU (?:adaptive control|shadow evaluation|model weights|model training|adaptive service: tried)[^\n]*"
PROGRAMS = {"cube": (320, 240), "small": (128, 96)}
LOADS = (0, 1, 2, 4)                      # background threads
STORE_BYTES = 16 * 2048 * 64              # the store's budget (#474): 2 MiB
TRAIN_MINUTE_MS = 3000                    # the trainer's CPU in any minute (#476)
LATENCY_SLACK = 1.5                       # input p95 learning, against the rule alone (as #476)
FRAME_SLACK = 1.15                        # frame time learning, against the rule alone


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


def complete(status):
    """The whole status line: it ends with the shadow evaluation's part"""
    return "agree" in status and "rule_err" in status


class Soak(Boot):
    def status(self):
        """`cpuadapt`; the serial line may still be half written when read"""
        at = len(self.log())
        s = fields(self.command("cpuadapt", STATUS, 1.0))
        if not complete(s):
            time.sleep(2)
            lines = [fields(l) for l in re.findall(STATUS, self.log()[at:])]
            s = next((x for x in reversed(lines) if complete(x)), s)
        return s

    def stats(self, start=0):
        out = []
        for line in self.stat_lines()[start:]:
            try:
                out += [s for s in C.T.parse([line]) if "cost_us" in s]
            except ValueError:
                pass
        return out

    def drawing(self, n=2):
        return any(s["frames"] for s in self.stats()[-n:])

    def program(self, name, seconds):
        """cube3d for `seconds`, in front; it quits by itself (--bench). Its
        output stays in the terminal: the telemetry's frames tell it runs."""
        w, h = PROGRAMS[name]
        for left in (2, 1, 0):                # under load a key may be lost
            time.sleep(1.0)
            self.typ(f"cube3d {w} {h} --software --bench {seconds}")
            try:
                wait(self.drawing, "cube3d's frames", 40)
                break
            except RuntimeError:
                self.key("ret")
                if not left:
                    raise
        time.sleep(seconds)
        wait(lambda: not self.drawing(3), "cube3d's end", 120)
        time.sleep(2)


def activity(rng):
    """(program or None, background threads, seconds)"""
    kind = rng.random()
    seconds = rng.choice((90, 120, 180, 240))
    if kind < 0.55:
        return rng.choice(("cube", "cube", "small")), rng.choice(LOADS), seconds
    if kind < 0.75:
        return None, rng.choice(LOADS[1:]), seconds
    return None, 0, rng.choice((60, 120, 180))  # a rest: the trainer may run


def do(b, rng, act):
    program, load, seconds = act
    if load:
        b.command(f"cpuload {load} {seconds + 20}", r"cpuload: \d+ background .*", 1.0)
    if program:
        b.program(program, seconds)
    else:
        time.sleep(seconds)
    if load and program:
        time.sleep(5)


def one_boot(iso, disk, out, i, minutes, cpus, rng):
    work = out / f"boot{i:02d}"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir()
    polls = []
    acts = []
    ending = "shutdown" if i % 3 == 2 else "cut"
    start = time.time()
    with Soak(iso, disk, work, cpus) as b:
        wait(lambda: "CPU model weights (boot)" in b.log(), "the weights at boot", 120)
        b.command(f"cpustat record {min(3600, minutes * 60 + 600)}", r"cpustat-stream: .*", 1.0)
        b.start_mouse()
        deadline = start + minutes * 60
        while time.time() < deadline:
            act = activity(rng)
            t0 = time.time()
            try:
                do(b, rng, act)
                ok = True
            except RuntimeError as e:
                print(f"boot {i}: {act}: {e}", flush=True)
                ok = False
                b.key("esc")
                time.sleep(3)
            acts.append({"act": act, "ok": ok, "s": round(time.time() - t0)})
            try:
                s = b.status()
                s["t"] = round(time.time() - start)
                polls.append(s)
                print(f"boot {i} +{s['t']:5}s {act}: mode={s.get('mode')} train={s.get('train')} "
                      f"weights={s.get('weights_version')} shadow={s.get('shadow')} wins={s.get('wins')} "
                      f"rule_err={s.get('rule_err')} model_err={s.get('model_err')} takes={s.get('takes')}",
                      flush=True)
            except RuntimeError as e:
                print(f"boot {i}: no status: {e}", flush=True)
        b.stop.set()                          # the mouse, before QEMU goes
        b.mover.join(timeout=5)
        if ending == "cut":
            # During a training run, if one starts within two minutes
            until = time.time() + 120
            while time.time() < until:
                try:
                    if b.status().get("train") == "training":
                        ending = "cut-training"
                        break
                except RuntimeError:
                    pass
                time.sleep(10)
            b.cut()
        else:
            try:
                b.command("shutdown --confirm", r"power: confirmed shutdown", 1.0)
                b.vm.wait(timeout=30)
            except Exception:
                ending = "shutdown-failed-cut"
                b.cut()
        samples = b.stats()
        events = re.findall(EVENTS, b.log())
    (work / "polls.jsonl").write_text("".join(json.dumps(p) + "\n" for p in polls))
    records, invalid = X.read_segments(disk)
    weights = W.read(disk)
    return {"boot": i, "minutes": round((time.time() - start) / 60, 1), "ending": ending,
            "activities": acts, "events": events, "last": last_complete(polls),
            "polls": len(polls), "store": X.summary(records, invalid), "store_bytes": store_bytes(disk),
            "weights": weights, "latency_p95": p95(samples), "frame_us": frames(samples),
            "ram_free_kib": [samples[0]["ram_free_kib"], samples[-1]["ram_free_kib"]] if samples else None}


def last_complete(polls):
    return next((p for p in reversed(polls) if complete(p)), None)


def store_bytes(disk):
    """The bytes of /var/lib/cpuadapt on the disk, from mdir"""
    r = subprocess.run(["mdir", "-a", "-i", str(disk), "::/var/lib/cpuadapt/"], capture_output=True, text=True,
                       env=dict(os.environ, MTOOLS_NO_VFAT="1"))
    total = 0
    for line in r.stdout.splitlines():
        m = re.match(r"^(\S+)\s+(\S+)\s+(\d[\d ]*)\s+\d", line)
        if m and m.group(1) not in (".", ".."):
            total += int(m.group(3).replace(" ", ""))
    return total


def p95(samples):
    v = [s["p95_us"] for s in samples if s.get("p95_us") is not None]
    return round(statistics.median(v)) if v else None


def frames(samples):
    v = [s["frame_us"] for s in samples if s.get("frame_us")]
    return round(statistics.median(v)) if v else None


def compare(iso, disk, out, minutes, cpus):
    """The same work on copies of the disk: the rule alone, then learning"""
    r = {}
    for name, mode in (("rule", "observe"), ("learn", "learn")):
        work = out / f"compare-{name}"
        if work.exists():
            shutil.rmtree(work)
        work.mkdir()
        with C.Desktop(iso, disk, work, cpus, mode=mode) as d:
            if name == "rule":
                d.command("cpuadapt active rule", STATUS, 1.0)
            d.command(f"cpustat record {minutes * 60 + 300}", r"cpustat-stream: .*", 1.0)
            d.start_mouse()
            d.command(f"cpuload 2 {minutes * 60 + 60}", r"cpuload: \d+ background .*", 1.0)
            begin = len(d.stat_lines())
            d.typ(f"cube3d 320 240 --software --bench {minutes * 60}")
            wait(lambda: any(s["frames"] for s in d.stats()[-2:]), "cube3d's frames", 60)
            time.sleep(minutes * 60)
            wait(lambda: not any(s["frames"] for s in d.stats()[-3:]), "cube3d's end", 120)
            samples = [s for s in d.stats(begin) if s.get("frame_us")]
            st = fields(d.command("cpuadapt", STATUS, 1.0))
        r[name] = {"samples": len(samples), "latency_p95": p95(samples), "frame_us": frames(samples),
                   "bg_units": round(statistics.mean(s["bg_units"] for s in samples)) if samples else None,
                   "quota": round(statistics.mean(s["quota"] for s in samples), 1) if samples else None,
                   "mode": st.get("mode")}
        print(f"compare {name}: {r[name]}", flush=True)
    return r


def offline(disk):
    """The rule's and the model's recorded proposals against the label, on all
    the records kept: mean error in thousandths of a 5-point step, per boot"""
    records, invalid = X.read_segments(disk)
    per = {}
    for e, label in S.label_records(records):
        if label is None:
            continue
        p = per.setdefault(e["boot"], [0, 0, 0])
        p[0] += 1
        p[1] += abs(e["rule_pp"] - label) * 1000 // 5
        p[2] += abs(e["model_pp"] - label) * 1000 // 5
    return {b: {"labelled": n, "rule_err": r // n, "model_err": m // n} for b, (n, r, m) in sorted(per.items())}


def check(report):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    boots = report["boots"]
    last_number = 0
    saved = None                              # the learned weights on disk after the last boot
    for b in boots:
        tag = f"boot {b['boot']}"
        st = b["store"]
        # A cut halfway through a write may leave one partial record per boot
        expect(st["invalid"] <= b["boot"] + 1, f"{tag}: {st['invalid']} damaged records")
        expect(st["unique_numbers"], f"{tag}: repeated record numbers")
        expect(st["last"] is not None and st["last"] > last_number, f"{tag}: no new records ({st['last']})")
        last_number = st["last"] or last_number
        expect(b["store_bytes"] <= STORE_BYTES + 3 * W.FILE_BYTES, f"{tag}: {b['store_bytes']} bytes on disk")
        w = b["weights"]
        expect(w["learned.tmp"] is None, f"{tag}: learned.tmp left over")
        boot_line = next((e for e in b["events"] if e.startswith("CPU model weights (boot)")), "")
        if saved:
            # The weights saved before the cut or the shutdown come back, exactly
            expect(f"version {saved['model_version']}, crc {saved['crc']}" in boot_line,
                   f"{tag}: booted with {boot_line!r}, {saved} was on disk")
        if w["learned.mdl"]:
            expect(w["learned.mdl"]["valid"], f"{tag}: learned.mdl damaged: {w['learned.mdl']}")
            saved = w["learned.mdl"]
        for p in [b["last"]] if b["last"] else []:
            expect(int(p.get("minute_cpu_ms", 0)) <= TRAIN_MINUTE_MS, f"{tag}: trainer {p.get('minute_cpu_ms')} ms in a minute")
            expect(p.get("store") == "ok", f"{tag}: store {p.get('store')}")
            # The writer at low priority lost records under load (fixed in #480)
            expect(p.get("store_dropped") == "0", f"{tag}: {p.get('store_dropped')} records dropped")
    c = report.get("compare")
    if c:
        rl, ln = c["rule"], c["learn"]
        expect(rl["latency_p95"] and ln["latency_p95"], "compare: no latency samples")
        if rl["latency_p95"] and ln["latency_p95"]:
            expect(ln["latency_p95"] <= rl["latency_p95"] * LATENCY_SLACK + 5000,
                   f"compare: input p95 {ln['latency_p95']} us learning, {rl['latency_p95']} us with the rule")
        if rl["frame_us"] and ln["frame_us"]:
            expect(ln["frame_us"] <= rl["frame_us"] * FRAME_SLACK,
                   f"compare: frame {ln['frame_us']} us learning, {rl['frame_us']} us with the rule")
    return problems


def summarize(report):
    print("boot ending        min  records  bytes    weights(v)  train_runs  evals  takes gives  "
          "shadow  rule_err model_err  p95_ms frame_ms")
    for b in report["boots"]:
        p = b["last"] or {}
        lm = b["weights"]["learned.mdl"]
        print(f"{b['boot']:4} {b['ending']:13} {b['minutes']:5} {b['store']['records']:8} {b['store_bytes']:8} "
              f"{(lm or {}).get('model_version', '-'):>10}  {p.get('train_runs', '-'):>10} {p.get('evaluations', '-'):>6} "
              f"{p.get('takes', '-'):>5} {p.get('gives', '-'):>5}  {p.get('shadow', '-'):>6} {p.get('rule_err', '-'):>8} "
              f"{p.get('model_err', '-'):>9}  {(b['latency_p95'] or 0) / 1000:6.1f} {(b['frame_us'] or 0) / 1000:8.1f}")
    for b in report["boots"]:
        for e in b["events"]:
            if "adaptive control" in e or "(saved)" in e or "(boot)" in e:
                print(f"  boot {b['boot']}: {e}")
    if "offline" in report:
        print("offline, per boot (labelled, rule_err, model_err):",
              {k: (v["labelled"], v["rule_err"], v["model_err"]) for k, v in report["offline"].items()})
    if report.get("compare"):
        print("compare:", report["compare"])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("iso", type=Path)
    ap.add_argument("seed", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("--hours", type=float, default=4.0)
    ap.add_argument("--boot-minutes", type=int, default=40)
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--compare", type=int, default=0, metavar="MINUTES")
    ap.add_argument("--rng", type=int, default=480)
    ap.add_argument("--report", action="store_true", help="only print the report in OUT")
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    path = args.out / "report.json"
    report = json.loads(path.read_text()) if path.exists() else {"boots": []}
    disk = args.out / "disk.img"
    if not args.report:
        if not disk.exists():
            shutil.copyfile(args.seed, disk)
        total = sum(b["minutes"] for b in report["boots"])
        while total < args.hours * 60:
            i = len(report["boots"])
            rng = random.Random(args.rng * 1000 + i)
            b = one_boot(args.iso, disk, args.out, i, min(args.boot_minutes, max(10, round(args.hours * 60 - total))),
                         args.cpus, rng)
            report["boots"].append(b)
            total += b["minutes"]
            path.write_text(json.dumps(report, indent=1) + "\n")
        report["offline"] = offline(disk)
        if args.compare and not report.get("compare"):
            report["compare"] = compare(args.iso, disk, args.out, args.compare, args.cpus)
        path.write_text(json.dumps(report, indent=1) + "\n")
    for b in report["boots"]:
        polls = args.out / f"boot{b['boot']:02d}" / "polls.jsonl"
        if polls.exists():
            b["last"] = last_complete([json.loads(l) for l in polls.read_text().splitlines() if l.strip()])
    summarize(report)
    problems = check(report)
    for p in problems:
        print("FAIL:", p)
    print("cpu soak: " + ("FAIL" if problems else "PASS"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
