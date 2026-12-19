#!/usr/bin/env python3
"""The background CPU quota in QEMU (#78, kernel/docs/cpu_quota.md).

Boots KOs (protected mode, 2 vCPU by default) and opens a terminal, with
QMP moving the mouse all along. Then it starts a reproducible load: one
background thread per CPU, plus (with 2 CPUs or more) one foreground
thread, which is never a background task and so is excluded from the
quota. Under that load it:

  1. checks that the control is off by default (a change is refused);
  2. turns it on and measures the load at the normal quota (100%);
  3. lowers the quota 10 points at a time down to its 20% floor, checking
     that changes are refused inside the 5 s cooldown, that invalid
     actions and leases are refused, and that going under 20% is clamped;
  4. measures at 20%: background CPU within the quota, still progressing,
     the foreground thread and the input not worse off;
  5. renews with a short lease and lets it lapse: back to 100% on its own,
     and background CPU back up;
  6. lowers it again and turns the control off: back to 100% at once.

usage: cpu_quota_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
import os
from pathlib import Path
import re
import statistics
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cpu_telemetry_test import Desktop  # noqa: E402

QUOTA_RE = r"cpuquota: result=\S+ enabled=\d .*"


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


def complete(samples):
    return [s for s in samples if s["complete"]]


def med(samples, key):
    vals = [s[key] for s in complete(samples) if s.get(key) is not None]
    return statistics.median(vals) if vals else None


def run(iso, seed, work, cpus):
    out = {"commands": []}
    with Desktop(iso, seed, work, cpus) as d:
        d.start_mouse()

        def quota(args, settle=2.0):
            line = d.command(f"cpuquota {args}".strip(), QUOTA_RE, settle)
            out["commands"].append((args, line))
            return fields(line)

        # The refusals first, before any load, while typing is quick
        out["off_by_default"] = quota("-10")
        out["on"] = quota("on")
        out["first"] = quota("-10 60")
        out["too_soon"] = quota("-5", settle=0)         # typed at once: inside the 5 s cooldown
        out["bad_action"] = quota("-7")
        out["bad_lease"] = quota("-10 99")
        out["reset"] = quota("off")
        out["on_again"] = quota("on")

        d.command(f"cpuload {cpus} 240", r"cpuload: \d+ background .*")
        # The excluded foreground thread needs a CPU of its own to be compared
        # fairly: on one CPU, a task preempted by the desktop goes to the back
        # of its queue and loses the rest of its slice, so with the mouse
        # moving the foreground thread starves the background one already at
        # 100% (kernel/docs/cpu_quota.md). There the desktop is the excluded work.
        out["foreground"] = cpus >= 2
        if out["foreground"]:
            d.command("cpuload 1 240 fg", r"cpuload: \d+ foreground .*")
        out["normal"] = d.samples(6, 8)

        # Down to the floor, 10 points at a time, a minute's lease each. A
        # reply means KOs made the change: 5.5 s after it, the next one is
        # past the cooldown however long typing takes.
        steps = []
        while not steps or (steps[-1]["quota_pct"] != "20.0" and len(steps) < 10):
            steps.append(quota("-10 60", settle=0))
            time.sleep(5.5)
        out["clamped"] = quota("-10 60", settle=0)
        out["steps"] = steps
        out["floor"] = d.samples(6, 8)

        # Renew with a 3 s lease, and let it lapse
        out["renewed"] = quota("0 3", settle=0)
        time.sleep(6)
        out["lapsed"] = quota("")
        out["after_lapse"] = d.samples(5, 7)

        # Lower it again, then turn the control off
        time.sleep(2)
        out["lowered"] = quota("-10 60")
        out["off"] = quota("off")
        out["refused_off"] = quota("-10 60")
    return out


def check(r, cpus):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    f = r["off_by_default"]
    expect(f["result"] == "disabled" and f["quota_pct"] == "100.0", f"control not off by default: {f}")
    expect(r["on"]["result"] == "on" and r["on"]["enabled"] == "1", f"control did not turn on: {r['on']}")
    expect(r["first"]["result"] == "ok" and r["first"]["quota_pct"] == "90.0", f"first change: {r['first']}")
    expect(r["reset"]["result"] == "off" and r["reset"]["quota_pct"] == "100.0", f"off: {r['reset']}")
    expect([s["result"] for s in r["steps"]] == ["ok"] * 8, f"steps: {[s['result'] for s in r['steps']]}")
    expect([s["quota_pct"] for s in r["steps"]] == [f"{q}.0" for q in range(90, 10, -10)],
           f"quotas: {[s['quota_pct'] for s in r['steps']]}")
    expect(r["too_soon"]["result"] == "too-soon" and r["too_soon"]["quota_pct"] == "90.0",
           f"change inside the cooldown: {r['too_soon']}")
    expect(r["bad_action"]["result"] == "invalid", f"-7 points: {r['bad_action']}")
    expect(r["bad_lease"]["result"] == "invalid", f"99 s lease: {r['bad_lease']}")
    expect(r["clamped"]["result"] == "clamped" and r["clamped"]["quota_pct"] == "20.0",
           f"below the floor: {r['clamped']}")

    normal, floor, after = r["normal"], r["floor"], r["after_lapse"]
    for name, group, q in (("normal", normal, 100.0), ("floor", floor, 20.0), ("after lapse", after, 100.0)):
        # A late wake-up of the sampler (TCG, a busy host) makes a long
        # window and a short one, both honestly marked incomplete
        expect(len(complete(group)) * 3 >= len(group) * 2, f"{name}: {len(group) - len(complete(group))} incomplete windows")
        expect(all(s["quota"] == q for s in complete(group)), f"{name}: quota {[s['quota'] for s in group]}, expected {q}")
    bg_normal, bg_floor, bg_after = med(normal, "bg_pct"), med(floor, "bg_pct"), med(after, "bg_pct")
    fg_normal = med(normal, "cpu_pct") - bg_normal
    fg_floor = med(floor, "cpu_pct") - bg_floor
    expect(bg_normal >= 40, f"background at 100%: only {bg_normal}% of the CPU")
    expect(all(s["bg_pct"] <= 22.0 for s in complete(floor)),
           f"background over the 20% quota: {[s['bg_pct'] for s in complete(floor)]}")
    expect(all(s["bg_units"] > 0 for s in complete(floor)), "background work stopped at the floor")
    if r.get("foreground", True):
        expect(fg_floor >= fg_normal - 5, f"foreground thread lost CPU: {fg_normal:.1f}% -> {fg_floor:.1f}%")
    expect(med(floor, "p95_us") <= med(normal, "p95_us") * 1.5 + 10000,
           f"input p95 {med(normal, 'p95_us')} -> {med(floor, 'p95_us')} us")
    expect(r["renewed"]["result"] == "ok" and r["renewed"]["quota_pct"] == "20.0" and
           0 < int(r["renewed"]["lease_ms"]) <= 3000, f"renewal: {r['renewed']}")
    expect(r["lapsed"]["quota_pct"] == "100.0" and r["lapsed"]["lease_ms"] == "0" and
           int(r["lapsed"]["expired"]) >= 1, f"lease did not lapse: {r['lapsed']}")
    expect(bg_after >= 0.8 * bg_normal, f"background after the lapse {bg_after}%, normal {bg_normal}%")
    expect(r["lowered"]["result"] == "ok" and r["lowered"]["quota_pct"] == "90.0", f"lower again: {r['lowered']}")
    expect(r["off"]["result"] == "off" and r["off"]["quota_pct"] == "100.0" and r["off"]["enabled"] == "0",
           f"off did not restore 100%: {r['off']}")
    expect(r["refused_off"]["result"] == "disabled", f"change while off: {r['refused_off']}")

    print("| Median of complete windows | Quota 100% | Quota 20% | After the lapse |")
    print("| --- | --- | --- | --- |")
    for label, key in (("CPU %", "cpu_pct"), ("background %", "bg_pct"), ("background units/s", "bg_units"),
                       ("input p95 (ms)", "p95_us")):
        vals = [med(g, key) for g in (normal, floor, after)]
        if key == "p95_us":
            vals = [v / 1000 for v in vals]
        print(f"| {label} | " + " | ".join(f"{v:.1f}" for v in vals) + " |")
    print(f"| foreground % (CPU − background) | {fg_normal:.1f} | {fg_floor:.1f} | "
          f"{med(after, 'cpu_pct') - bg_after:.1f} |")
    return problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--cpus", type=int, default=int(os.environ.get("KOS_QEMU_CPUS", "2")))
    p.add_argument("--json", type=Path)
    args = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-quota-") as d:
        r = run(args.iso.resolve(), args.seed.resolve(), Path(d), args.cpus)
    if args.json:
        args.json.write_text(json.dumps(r, indent=2))
    problems = check(r, args.cpus)
    for line in problems:
        print("FAIL:", line)
    print(f"CPU quota: {'FAIL' if problems else 'PASS'} ({args.cpus} vCPU)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
