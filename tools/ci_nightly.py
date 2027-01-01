#!/usr/bin/env python3
"""Read-only, bounded nightly reporting for the full CI graph on main."""
import argparse
from collections import Counter
import concurrent.futures
import hashlib
import io
import json
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
from ci_metrics import parse_log, seconds, stats, summarize_job
from ci_ring3_shards import SHARDS
from net_matrix_report import GROUPS

REPORT = "Nightly regression report"
MAX_JOBS = 256
MAX_LOG = 16 * 1024 * 1024
MAX_METRICS = 64 * 1024
HISTORY_LIMIT = 30
MIN_BASELINE = 7
MAX_SECONDS = 7 * 86400
SHA = re.compile(r"[0-9a-f]{40}")
FINGERPRINT = re.compile(r"[0-9a-f]{64}")
EVENTS = {"schedule", "workflow_dispatch"}
SUCCESS = "success"
CAUSES = {"timeout", "concurrency", "cancelled_unattributed", "step_failure",
          "multiple_phase_failures", "apt_infrastructure", "dependency_install_failure",
          "dependency_failure", "configure_failure", "build_failure", "test_timeout",
          "assertion_failure", "test_failure", "mixed_failure", "external_download_failure",
          "execution_failure", "phase_timeout", "job_budget_exhausted", "interrupted",
          "orphaned_process", "unknown"}
CONCLUSIONS = {"success", "failure", "cancelled", "skipped", "timed_out", "neutral",
               "action_required", "startup_failure", "stale", "unknown"}
FIELDS = ("latency_seconds", "runner_seconds", "cache_hits", "cache_misses",
          "cache_jobs", "log_jobs", "jobs", "attempts", "cancelled", "failed",
          "apt_hits", "apt_misses", "apt_rejections", "apt_restored_bytes",
          "pinned_hits", "pinned_misses", "pinned_rejections")


def integer(value, low=0, high=10**14):
    return type(value) is int and low <= value <= high


def number(value, low=0, high=MAX_SECONDS):
    return type(value) in (int, float) and low <= value <= high and math.isfinite(value)


def api(path, limit=MAX_METRICS, raw=False):
    # No credentials on argv, no raw logs in files or summaries. A temporary
    # file prevents stdout accumulating in memory; time/size checks bound parsing.
    with tempfile.TemporaryFile() as output:
        subprocess.run(["gh", "api", path], stdout=output, stderr=subprocess.DEVNULL,
                       check=True, timeout=30)
        if output.tell() > limit:
            raise ValueError("API response too large")
        output.seek(0)
        data = output.read(limit + 1)
    return data if raw else json.loads(data)


def expected_jobs(reuse):
    # Bound to the same graph as the mandatory CI gate, not a second suite.
    base = {"CI test selection", "CI coverage",
            "Ring 3 isolation (1 vCPU)", "Ring 3 isolation (4 vCPU)",
            "prepare-dependencies / Prepare verified APT archives",
            "net / NET matrix evidence", "lan / normal-image", "lan / normal-console",
            "lan / help-without-portcheck", "http / laboratory",
            "tls / laboratory", "renderer / isolated-renderer",
            "renderer / javascript-engine", "renderer / page-fetch",
            "renderer / regressions", "renderer / budgets",
            "x86_64 / x86-64 (BIOS test ISO and UEFI, 1 and 4 vCPU)"}
    base.update(f"Ring 3 shard ({cpu} vCPU, {group})"
                for cpu in (1, 4) for group in SHARDS)
    base.update(f"net / Network ({group}, 1 and 4 vCPU)" for group in GROUPS)
    if reuse:
        base.add("prepare-images / Build immutable ISO and FAT32 profiles")
    return base


def latest_jobs(jobs, attempt):
    # Failed-job retries may carry successful jobs from an earlier attempt.
    # A previous success must never mask a newer failed or unfinished job.
    if not isinstance(jobs, list) or len(jobs) > MAX_JOBS:
        raise ValueError("invalid jobs list")
    result, identities, ids = {}, set(), set()
    for j in jobs:
        name, a, ident = j.get("name"), j.get("run_attempt"), j.get("id")
        if not isinstance(name, str) or not name or not integer(a, 1, attempt) or not integer(ident, 1):
            raise ValueError("invalid job identity")
        if (name, a) in identities or ident in ids:
            raise ValueError("duplicate job execution")
        identities.add((name, a))
        ids.add(ident)
        if name != REPORT and (name not in result or a > result[name]["run_attempt"]):
            result[name] = j
    return result


def net_evidence(path, sha, run_id, attempt):
    try:
        if path.is_symlink() or not path.is_file() or path.stat().st_size > MAX_METRICS:
            return False
        lines = path.read_text(encoding="utf-8").splitlines()
    except (OSError, UnicodeError):
        return False
    identity = re.fullmatch(r"- GitHub Actions run (\d+), attempt (\d+); matrix job conclusion: `success`",
                            next((line for line in lines if line.startswith("- GitHub Actions run ")), ""))
    return (lines.count("**Result: PASS**") == 1
            and lines.count(f"- Tested checkout revision: `{sha}`") == 1
            and identity is not None and int(identity[1]) == run_id and 1 <= int(identity[2]) <= attempt
            and lines.count("- Successful required stages: 59/59. A stage is not a CPU-specific test count.") == 1)


def workload(root, reuse, cache):
    # Changes in the graph or test plan start a new comparison cohort.
    h = hashlib.sha256(f"images={int(reuse)};ccache={int(cache)}".encode())
    paths = sorted((root / ".github/workflows").glob("*.yml"))
    paths += sorted((root / ".github/actions").glob("*/action.yml"))
    paths += [root / "tools" / name for name in
              ("ci_ring3_shards.py", "ci_selection.py", "net_matrix_report.py", "ci_nightly.py")]
    for path in paths:
        h.update(str(path.relative_to(root)).encode() + b"\0" + path.read_bytes() + b"\0")
    return h.hexdigest()


def verdict(jobs, attempt, reuse, gate, net_ok):
    current = latest_jobs(jobs, attempt)
    missing = expected_jobs(reuse) - current.keys()
    unsuccessful = [name for name in expected_jobs(reuse) & current.keys()
                    if current[name].get("status") != "completed" or current[name].get("conclusion") != SUCCESS]
    # New test jobs may be added after this issue: do not overlook any failure.
    unsuccessful += [name for name, j in current.items() if name not in expected_jobs(reuse)
                     and (j.get("status") != "completed" or j.get("conclusion") not in {SUCCESS, "skipped"})]
    return not missing and not unsuccessful and gate and net_ok, len(missing), len(unsuccessful)


def list_jobs(repo, run_id):
    jobs = []
    for page in range(1, 5):
        payload = api(f"repos/{repo}/actions/runs/{run_id}/jobs?filter=all&per_page=100&page={page}", 4*1024*1024)
        total = payload["total_count"]
        if not integer(total, 1, MAX_JOBS):
            raise ValueError("invalid job count")
        jobs.extend(payload["jobs"])
        if len(jobs) == total:
            return jobs
        if not payload["jobs"] or len(jobs) > total:
            break
    raise ValueError("incomplete job pagination")


def read_log(repo, job, run):
    try:
        log = api(f"repos/{repo}/actions/jobs/{job['id']}/logs", MAX_LOG, True).decode("utf-8", "replace")
        return summarize_job(job, run, log)
    except (OSError, ValueError, subprocess.SubprocessError):
        return summarize_job(job, run, None)


def measure(jobs, run, logs):
    # Do not count this reporting job; measure the entire real check graph.
    attempts = [j for j in jobs if j["name"] != REPORT]
    current = latest_jobs(jobs, run["run_attempt"])
    executed = [j for j in current.values() if j.get("conclusion") != "skipped"]
    spans = [seconds(j.get("started_at"), j.get("completed_at")) for j in attempts
             if j.get("conclusion") != "skipped"]
    ends = [seconds(run.get("created_at"), j.get("completed_at")) for j in executed]
    log_rows = [r for r in logs if r["log"] is not None]
    cache = [r["log"]["compiler_stats"] for r in log_rows if r["log"].get("compiler_stats") is not None]
    apt = [m for r in log_rows for m in r["log"].get("dependency_cache", [])]
    pinned = [m for r in log_rows for m in r["log"].get("pinned_cache", {}).values()]
    causes = Counter()
    for r in logs:
        if r["conclusion"] in ("failure", "cancelled", "timed_out"):
            cause = r.get("cause")
            causes[cause if cause in CAUSES else "unknown"] += 1
    conclusions = Counter(j.get("conclusion") if j.get("conclusion") in CONCLUSIONS else "unknown"
                          for j in attempts)
    return {
        "latency_seconds": max(ends) if ends and all(number(v) for v in ends) else None,
        "runner_seconds": sum(spans) if spans and all(number(v) for v in spans) else None,
        "cache_hits": sum(r["direct_cache_hit"] + r["preprocessed_cache_hit"] for r in cache),
        "cache_misses": sum(r["cache_miss"] for r in cache),
        "cache_jobs": len(cache), "log_jobs": len(log_rows),
        "apt_hits": sum(m["outcome"] == "hit" for m in apt),
        "apt_misses": sum(m["outcome"] == "miss" for m in apt),
        "apt_rejections": sum(m["outcome"] == "rejected" for m in apt),
        "apt_restored_bytes": sum(m["bytes"] for m in apt if m["outcome"] == "hit"),
        "pinned_hits": sum(m["outcome"] == "hit" for m in pinned),
        "pinned_misses": sum(m["outcome"] == "miss" for m in pinned),
        "pinned_rejections": sum(m["outcome"] == "rejected" for m in pinned),
        "jobs": len(executed), "attempts": len(attempts),
        "cancelled": conclusions["cancelled"] + conclusions["timed_out"],
        "failed": conclusions["failure"], "causes": dict(causes),
    }


def validate_history(data, run, plan):
    # Artifacts are data, never executed or extracted to a directory.
    if not isinstance(data, dict) or set(data) != {
        "schema", "run_id", "revision", "attempt", "event", "plan", "coverage_ok",
        "metrics", "net_ok", "regression"
    }:
        return None
    if (data["schema"] != 1 or type(data["schema"]) is not int
            or data["run_id"] != run["id"] or data["revision"] != run["head_sha"]
            or data["attempt"] != run["run_attempt"] or data["event"] != run["event"]
            or not integer(data["run_id"], 1) or not integer(data["attempt"], 1, 1000)
            or not SHA.fullmatch(str(data["revision"])) or data["event"] not in EVENTS
            or not FINGERPRINT.fullmatch(str(data["plan"])) or data["plan"] != plan
            or type(data["coverage_ok"]) is not bool or type(data["net_ok"]) is not bool
            or type(data["regression"]) is not bool):
        return None
    m = data["metrics"]
    if not isinstance(m, dict) or set(m) != set(FIELDS) | {"causes"}:
        return None
    if any(not integer(m[k]) for k in FIELDS[2:]):
        return None
    if any(m[k] is not None and not number(m[k]) for k in FIELDS[:2]):
        return None
    if (m["jobs"] > m["attempts"] or m["log_jobs"] > m["attempts"]
            or m["cache_jobs"] > m["log_jobs"] or m["attempts"] > MAX_JOBS
            or m["cancelled"] + m["failed"] > m["attempts"]
            or not isinstance(m["causes"], dict) or not set(m["causes"]) <= CAUSES
            or any(not integer(v, 1, MAX_JOBS) for v in m["causes"].values())):
        return None
    return data


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("duplicate JSON field")
        result[key] = value
    return result


def artifact_metrics(repo, run, plan):
    url = f"repos/{repo}/actions/runs/{run['id']}/artifacts?name=kos-nightly-metrics-attempt-{run['run_attempt']}"
    data = api(url, 512*1024)
    candidates = [a for a in data["artifacts"] if a.get("name") == f"kos-nightly-metrics-attempt-{run['run_attempt']}"
                  and a.get("expired") is False and integer(a.get("id"), 1)
                  and integer(a.get("size_in_bytes"), 1, 2*MAX_METRICS)]
    if len(candidates) != 1:
        return None
    blob = api(f"repos/{repo}/actions/artifacts/{candidates[0]['id']}/zip", 2*MAX_METRICS, True)
    with zipfile.ZipFile(io.BytesIO(blob)) as archive:
        names = archive.infolist()
        if (len(names) != 2 or {n.filename for n in names} != {"metrics.json", "summary.md"}
                or any(n.file_size > MAX_METRICS for n in names)):
            return None
        return validate_history(json.loads(archive.read("metrics.json"), object_pairs_hook=unique_object), run, plan)


def history(repo, run, plan):
    candidates = {}
    for event in sorted(EVENTS):
        try:
            page = api(f"repos/{repo}/actions/workflows/{run['workflow_id']}/runs?branch=main&event={event}&status=completed&per_page={HISTORY_LIMIT}", 2*1024*1024)
        except (OSError, ValueError, subprocess.SubprocessError, KeyError):
            continue
        if not isinstance(page, dict) or not isinstance(page.get("workflow_runs"), list):
            continue
        for r in page["workflow_runs"][:HISTORY_LIMIT]:
            if not isinstance(r, dict) or not isinstance(r.get("created_at"), str):
                continue
            if (r.get("id") != run["id"] and integer(r.get("id"), 1)
                    and r.get("event") == event and r.get("head_branch") == "main"
                    and r.get("workflow_id") == run["workflow_id"] and r.get("status") == "completed"
                    and r.get("created_at", "") < run["created_at"]
                    and SHA.fullmatch(str(r.get("head_sha"))) and integer(r.get("run_attempt"), 1, 1000)):
                candidates[r["id"]] = r

    def read(r):
        try:
            return artifact_metrics(repo, r, plan)
        except (OSError, ValueError, KeyError, TypeError, RuntimeError, zipfile.BadZipFile, subprocess.SubprocessError):
            return None

    recent = sorted(candidates.values(), key=lambda r: r["created_at"], reverse=True)[:HISTORY_LIMIT]
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        return [v for v in pool.map(read, recent) if v is not None]


def baseline(data):
    comparable = [r["metrics"] for r in data if r["coverage_ok"] and r["net_ok"] and r["attempt"] == 1]
    return {f: stats([m[f] for m in comparable if m[f] is not None])
            for f in ("latency_seconds", "runner_seconds")}


def regression(data, trend):
    m = data["metrics"]
    # Measured threshold, never fabricate a baseline or mix retry duration.
    if data["attempt"] != 1 or not data["coverage_ok"]:
        return []
    alerts = []
    for key in ("latency_seconds", "runner_seconds"):
        b = trend[key]
        threshold = max(b["p50"] * 1.30, b["p50"] + 300) if b["n"] >= MIN_BASELINE else None
        if threshold is not None and m[key] is not None and m[key] > threshold:
            alerts.append(key)
    return alerts


def fmt(value, divisor=1):
    return "n/d" if value is None else f"{value/divisor:.1f}"


def render(data, trend, historical, missing, unsuccessful, alerts, profile):
    m = data["metrics"]
    lines = ["# KOs-System nightly regression", "",
             f"- Checkout: `{data['revision']}`; run {data['run_id']}, attempt {data['attempt']}.",
             f"- Event: {data['event']}; main; QEMU TCG reference only (not physical hardware).",
             f"- Full profiles: {profile}; Ring 3 and NET: 1/4 vCPU; LAN, HTTP, TLS and renderer.",
             f"- Coverage: {'PASS' if data['coverage_ok'] else 'INCOMPLETE / FAIL'}; NET {'59/59' if data['net_ok'] else 'missing/failed evidence'}; missing jobs {missing}, unsuccessful jobs {unsuccessful}.",
             "", "| Metric | This run | Historical p50 | Historical p95 | n |",
             "|---|---:|---:|---:|---:|"]
    for key, label in (("latency_seconds", "Elapsed minutes to last test job"), ("runner_seconds", "Runner minutes (all attempts, not billing)")):
        b = trend[key]
        lines.append(f"| {label} | {fmt(m[key],60)} | {fmt(b['p50'],60)} | {fmt(b['p95'],60)} | {b['n']} |")
    total = m["cache_hits"] + m["cache_misses"]
    lines += ["", f"- Compiler cache: {m['cache_hits']} hits / {m['cache_misses']} misses "
              f"({fmt(100*m['cache_hits']/total if total else None)}%); {m['cache_jobs']} measured job attempts.",
              f"- Verified APT manifest events: {m['apt_hits']} hits / {m['apt_misses']} misses / {m['apt_rejections']} rejected; {m['apt_restored_bytes']/1e6:.1f} MB restored.",
              f"- Pinned TLS/CA: {m['pinned_hits']} hits / {m['pinned_misses']} misses / {m['pinned_rejections']} rejected.",
              f"- Logs available: {m['log_jobs']}/{m['attempts']} attempts; missing telemetry is unknown, not zero.",
              f"- Failed: {m['failed']}; cancelled/timed out: {m['cancelled']}; observed causes: {json.dumps(m['causes'], sort_keys=True)}.",
              f"- Comparable historical artifacts: {len(historical)}; first-attempt successful coverage only for duration baselines (p95 requires 20, alerts require 7)."]
    if historical:
        prior_hits = sum(r["metrics"]["cache_hits"] for r in historical)
        prior_misses = sum(r["metrics"]["cache_misses"] for r in historical)
        reasons = Counter()
        for row in historical:
            reasons.update(row["metrics"]["causes"])
        lines += [f"- History: {prior_hits} compiler hits / {prior_misses} misses; "
                  f"{sum(r['metrics']['cancelled'] for r in historical)} cancellations/timeouts; causes {json.dumps(dict(reasons),sort_keys=True)}.",
                  f"- Historical APT: {sum(r['metrics']['apt_hits'] for r in historical)} manifest hits / {sum(r['metrics']['apt_misses'] for r in historical)} misses; "
                  f"pinned TLS/CA: {sum(r['metrics']['pinned_hits'] for r in historical)} hits / {sum(r['metrics']['pinned_misses'] for r in historical)} misses."]
    if alerts:
        lines += ["", "- Measured duration over threshold: " + ", ".join(alerts) + " (greater than p50 + 30% and +5 min)."]
    elif all(b["n"] < MIN_BASELINE for b in trend.values()):
        lines += ["", "- Duration alerting not calibrated yet; collecting comparable observations."]
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--net-report", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    env = os.environ
    try:
        repo, sha = env["GITHUB_REPOSITORY"], env["GITHUB_SHA"]
        run_id, attempt = int(env["GITHUB_RUN_ID"]), int(env["GITHUB_RUN_ATTEMPT"])
        event = env["GITHUB_EVENT_NAME"]
        if (not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", repo) or not SHA.fullmatch(sha)
                or not integer(run_id,1) or not integer(attempt,1,1000)
                or env.get("GITHUB_REF") != "refs/heads/main" or event not in EVENTS):
            raise ValueError("untrusted nightly context")
        run = api(f"repos/{repo}/actions/runs/{run_id}", 512*1024)
        if (run["id"] != run_id or run["head_sha"] != sha or run["run_attempt"] != attempt
                or run["event"] != event or run["head_branch"] != "main"
                or not integer(run["workflow_id"],1)):
            raise ValueError("run identity mismatch")
        jobs = list_jobs(repo, run_id)
        reuse, cache = env.get("KOS_CI_REUSE_IMAGES") != "0", env.get("KOS_CI_CCACHE") != "0"
        gate = (env.get("CI_SELECTION_MODE") == "full" and
                all(env.get("CI_" + key + "_RESULT") == SUCCESS for key in ("SELECTION","COVERAGE","ISOLATION")))
        net_ok = net_evidence(args.net_report, sha, run_id, attempt)
        ok, missing, unsuccessful = verdict(jobs, attempt, reuse, gate, net_ok)
        latest = [j for j in jobs if j["name"] != REPORT and j.get("status") == "completed"
                  and j.get("conclusion") != "skipped"]
        with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
            logs = list(pool.map(lambda j: read_log(repo,j,run), latest))
        metrics = measure(jobs, run, logs)
        plan = workload(Path.cwd(), reuse, cache)
        record = {"schema":1,"run_id":run_id,"revision":sha,"attempt":attempt,"event":event,
                  "plan":plan,"coverage_ok":ok,"net_ok":net_ok,"metrics":metrics,"regression":False}
        old = history(repo,run,plan)
        trend = baseline(old)
        alerts = regression(record,trend)
        record["regression"] = bool(alerts)
        profile = "normal, ring3-probes, ring3-media (" + ("verified reuse" if reuse else "local build") + ")"
        report = render(record,trend,old,missing,unsuccessful,alerts,profile)
        failed_ids = [str(j["id"]) for j in latest_jobs(jobs, attempt).values()
                      if j.get("conclusion") not in {SUCCESS, "skipped"}]
        if failed_ids:
            report += "\n- Inspect failed/incomplete job IDs: " + ", ".join(sorted(failed_ids)) + ".\n"
        (args.output/"metrics.json").write_text(json.dumps(record,indent=2,sort_keys=True)+"\n")
        (args.output/"summary.md").write_text(report)
        print(report,end="")
        if not ok:
            print("::error::Nightly coverage incomplete or failed; inspect suite evidence and retry only failed jobs.")
        elif alerts:
            print("::error::Measured nightly CI duration above historical threshold.")
        return 0 if ok and not alerts else 1
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError, zipfile.BadZipFile):
        failure = "# KOs-System nightly regression\n\nINCOMPLETE: nightly metadata or evidence unavailable.\n"
        (args.output/"summary.md").write_text(failure)
        print(failure + "::error::Nightly report could not verify the run identity or evidence.")
        return 1


if __name__ == "__main__":
    sys.exit(main())
