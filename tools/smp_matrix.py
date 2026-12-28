#!/usr/bin/env python3
"""The SMP regression matrix (#326): 1, 2 and 4 vCPUs, compared with a
reference and with thresholds fixed before measuring.

Two parts, each at every CPU count (or KOS_QEMU_CPUS):

  kernel threads  the probe ISO (-DKOS_SMP_BALANCE_TEST=ON), RUNS boots:
                  independent loads (steady), explicit affinity (pinned),
                  wake-ups (burst, ring, latency), priorities (priority),
                  interactive latency (latency: p95 from UnblockTask to the
                  woken thread running) and recovery at exit (exit).
                  Per-run checks: tools/smp_balance_test.py.
  Ring 3          the normal ISO and seed, text mode and desktop:
                  tools/smp_baseline.py's windows (idle, cpuload, smpbench,
                  kcc-user, one CPU-bound program) and its --check.

Across runs (medians), against the thresholds below and the reference
(REFERENCE, written with --write-reference):

  scaling     steady work at N CPUs >= SCALING x N x the work at 1 CPU
  throughput  steady work >= THROUGHPUT x the reference's
  latency     p95 <= LATENCY_P95_US, and <= max(LATENCY_FACTOR x the
              reference's, the reference's + LATENCY_SLACK_US)

A check that also fails with 1 vCPU is reported as such: one CPU cannot
show that SMP fails.

Usage: smp_matrix.py PROBE_ISO [ISO SEED] [--runs N] [--out DIR]
                     [--reference FILE] [--write-reference] [--kernel-only]
Writes DIR/smp-matrix.json and DIR/smp-matrix.md; exit status 1 on a failure.
"""
import argparse
import json
import os
from pathlib import Path
import statistics
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import smp_balance_test as probe  # noqa: E402

REFERENCE = Path(__file__).resolve().parent / "smp_matrix_reference.json"
SCALING = 0.6
THROUGHPUT = 0.75
LATENCY_FACTOR = 2.0
LATENCY_SLACK_US = 500
LATENCY_P95_US = 5000


def kernel_runs(iso, cpus, runs):
    out = []
    for run in range(runs):
        log = probe.boot(iso, cpus)
        phases = probe.parse(log)
        failures = probe.check(phases, cpus) if "smp-balance: done" in log else ["the probe did not finish"]
        for f in failures:
            print(f"SMP matrix: kernel threads, {cpus} vCPU, run {run + 1}: FAILED {f}", flush=True)
        if not failures:
            print(f"SMP matrix: kernel threads, {cpus} vCPU, run {run + 1}: PASS", flush=True)
        out.append({"phases": phases, "failures": failures})
    return out


def summary(runs):
    """Medians over the runs that finished"""
    def med(phase, key):
        values = [r["phases"][phase][key] for r in runs if r["phases"].get(phase, {}).get(key) is not None]
        return statistics.median(values) if values else None
    pr = [r["phases"]["priority"] for r in runs if "priority" in r["phases"]]
    return {
        "steady_work": med("steady", "work"),
        "pinned_work": med("pinned", "work"),
        "burst_migrations_per_thread_s": med("burst", "migrations_per_thread_s"),
        "steady_migrations_per_thread_s": med("steady", "migrations_per_thread_s"),
        "priority_ratio": statistics.median([p["high"] / max(p["normal"], 1) for p in pr]) if pr else None,
        "latency_p50_us": med("latency", "p50_us"),
        "latency_p95_us": med("latency", "p95_us"),
        "latency_max_us": med("latency", "max_us"),
        "exit_idle_min": min((min(r["phases"]["exit"]["idle"][1:] or [100]) for r in runs if "exit" in r["phases"]),
                             default=None),
    }


def ring3_runs(iso, seed, cpus, out):
    from shell_scrollback_test import run
    import smp_baseline
    results = {}
    for graphical in (False, True):
        scenario = smp_baseline.Baseline(cpus, out, graphical)
        with tempfile.TemporaryDirectory(prefix="kos-smp-matrix-") as work:
            run(iso, seed, graphical, Path(work), scenario=scenario)
        results[f"{cpus} vCPU, {'desktop' if graphical else 'text mode'}"] = {
            "windows": scenario.windows, "census": scenario.census}
    return results


def compare(kernel, reference):
    """Cross-run checks; returns {cpus: [failures]}"""
    failures = {}
    one = kernel.get("1", {}).get("summary", {})
    for cpus, data in kernel.items():
        s, f = data["summary"], []
        n = int(cpus)
        if n > 1 and one.get("steady_work") and s["steady_work"] is not None:
            need = SCALING * n * one["steady_work"]
            if s["steady_work"] < need:
                f.append(f"scaling: steady work {s['steady_work']:.0f} < {SCALING} x {n} x {one['steady_work']:.0f}")
        if s["latency_p95_us"] is not None and s["latency_p95_us"] > LATENCY_P95_US:
            f.append(f"latency: p95 {s['latency_p95_us']:.0f} us > {LATENCY_P95_US} us")
        ref = reference.get(cpus) if reference else None
        if ref:
            if s["steady_work"] is not None and s["steady_work"] < THROUGHPUT * ref["steady_work"]:
                f.append(f"throughput: steady work {s['steady_work']:.0f} < {THROUGHPUT} x reference "
                         f"{ref['steady_work']:.0f}")
            if s["latency_p95_us"] is not None and ref.get("latency_p95_us") is not None:
                limit = max(LATENCY_FACTOR * ref["latency_p95_us"], ref["latency_p95_us"] + LATENCY_SLACK_US)
                if s["latency_p95_us"] > limit:
                    f.append(f"latency: p95 {s['latency_p95_us']:.0f} us > {limit:.0f} us (reference "
                             f"{ref['latency_p95_us']:.0f} us)")
        failures[cpus] = f
    return failures


def fmt(v, unit=""):
    if v is None:
        return "—"
    return f"{v:.2f}{unit}" if isinstance(v, float) and v < 10 else f"{v:.0f}{unit}"


def markdown(result):
    out = ["## Kernel threads (probe, medians)\n",
           "| vCPU | Runs passed | Steady work (4 s) | Pinned work | Burst / steady migrations per thread·s | "
           "High : normal | Wake latency p50 / p95 / max | Idle after (CPUs 1+, min) | Cross-run checks |",
           "| --- | --- | --- | --- | --- | --- | --- | --- | --- |"]
    for cpus, data in result["kernel"].items():
        s = data["summary"]
        passed = sum(1 for r in data["runs"] if not r["failures"])
        checks = "; ".join(result["cross"].get(cpus, [])) or "pass"
        out.append(f"| {cpus} | {passed}/{len(data['runs'])} | {fmt(s['steady_work'])} | {fmt(s['pinned_work'])} | "
                   f"{fmt(s['burst_migrations_per_thread_s'])} / {fmt(s['steady_migrations_per_thread_s'])} | "
                   f"{fmt(s['priority_ratio'])} | {fmt(s['latency_p50_us'], ' µs')} / "
                   f"{fmt(s['latency_p95_us'], ' µs')} / {fmt(s['latency_max_us'], ' µs')} | "
                   f"{fmt(s['exit_idle_min'], ' %') if cpus != '1' else '—'} | {checks} |")
    if result.get("ring3"):
        import smp_baseline
        out.append("\n## Ring 3 (smp_baseline.py)\n")
        out.append(smp_baseline.markdown(result["ring3"]))
        failures = result.get("ring3_failures", [])
        out.append("Placement check: " + ("; ".join(failures) if failures else "pass") + "\n")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("probe_iso", type=Path)
    ap.add_argument("iso", type=Path, nargs="?")
    ap.add_argument("seed", type=Path, nargs="?")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--out", type=Path, default=Path("smp-matrix"))
    ap.add_argument("--reference", type=Path, default=REFERENCE)
    ap.add_argument("--write-reference", action="store_true")
    ap.add_argument("--kernel-only", action="store_true", help="skip the Ring 3 part")
    args = ap.parse_args()
    if not args.kernel_only and not (args.iso and args.seed):
        ap.error("ISO and SEED are needed for the Ring 3 part (or --kernel-only)")
    args.out.mkdir(parents=True, exist_ok=True)
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 2, 4]
    reference = None
    if args.reference.exists() and not args.write_reference:
        reference = json.loads(args.reference.read_text())

    result = {"kernel": {}, "ring3": {}}
    iso = args.probe_iso.resolve(strict=True)
    for cpus in counts:
        runs = kernel_runs(iso, cpus, args.runs)
        result["kernel"][str(cpus)] = {"runs": runs, "summary": summary(runs)}
    result["cross"] = compare(result["kernel"], reference)

    if not args.kernel_only:
        import smp_baseline
        for cpus in counts:
            os.environ["KOS_QEMU_CPUS"] = str(cpus)
            result["ring3"].update(ring3_runs(args.iso.resolve(strict=True), args.seed.resolve(strict=True),
                                              cpus, args.out))
            print(f"SMP matrix: Ring 3, {cpus} vCPU measured", flush=True)
        result["ring3_failures"] = smp_baseline.check(result["ring3"])

    (args.out / "smp-matrix.json").write_text(json.dumps(result, indent=2) + "\n")
    report = markdown(result)
    (args.out / "smp-matrix.md").write_text(report + "\n")
    print(report)
    if args.write_reference:
        args.reference.write_text(json.dumps({c: d["summary"] for c, d in result["kernel"].items()}, indent=2) + "\n")
        print(f"SMP matrix: reference written to {args.reference}")

    failed = []
    for cpus, data in result["kernel"].items():
        for i, r in enumerate(data["runs"]):
            failed += [(cpus, f"run {i + 1}: {f}") for f in r["failures"]]
        failed += [(cpus, f) for f in result["cross"][cpus]]
    failed += [("ring3", f) for f in result.get("ring3_failures", [])]
    one = {f.split(": ", 1)[-1].split(":")[0] for c, f in failed if c == "1"}
    for cpus, f in failed:
        phase = f.split(": ", 1)[-1].split(":")[0]
        note = " (fails with 1 vCPU too: not an SMP failure)" if cpus != "1" and phase in one else ""
        print(f"SMP matrix FAILED ({cpus}): {f}{note}", flush=True)
    if failed:
        sys.exit(1)
    print("SMP matrix: PASS", flush=True)


if __name__ == "__main__":
    main()
