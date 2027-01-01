#!/usr/bin/env python3
"""Read-only final CI rollout audit (#466): public numeric evidence, never raw logs."""
import argparse
from collections import Counter, defaultdict
import concurrent.futures
import io
import inspect
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

sys.dont_write_bytecode = True
from ci_metrics import STAMP, seconds, stats, summarize_job
from ci_nightly import api, expected_jobs, latest_jobs, list_jobs, net_evidence, unique_object, validate_history, REPORT, CAUSES, MAX_LOG, MAX_METRICS
from ci_ring3_shards import CPUS, SHARDS
from net_matrix_report import GROUPS

LEGACY = {"Ring 3", "Network integration", "Default LAN diagnostics",
          "Web HTTP lab", "Web TLS lab", "Web renderer isolation"}
BRIDGES = {f"Ring 3 isolation ({cpu} vCPU)" for cpu in CPUS}
LIGHT = BRIDGES | {"CI test selection", "CI coverage"}
SHA = re.compile(r"[a-f0-9]{40}")
IMAGE = re.compile(r"Image: (ubuntu-(?:22|24)\.04)")
VERSION = re.compile(r"Version: ([0-9]{8}(?:\.[0-9]{1,6}){1,3})")
CONCLUSIONS = {"success","failure","cancelled","timed_out","skipped","neutral","action_required",
               "startup_failure","stale","unknown"}
MAX_RUNS = 60
FULL_GATE = ("All six runtime suites succeeded; validating Ring 3 receipts next.",
             "All seven runtime suites succeeded; validating Ring 3 receipts and the architecture matrix next.")
CACHE_JOBS = ({"prepare-images / Build immutable ISO and FAT32 profiles", "lan / normal-image",
               "lan / normal-console", "lan / help-without-portcheck", "http / laboratory", "tls / laboratory",
               "renderer / isolated-renderer", "renderer / page-fetch", "renderer / budgets"}
              | {f"Ring 3 shard ({c} vCPU, {s})" for c in CPUS for s in SHARDS}
              | {f"net / Network ({g}, 1 and 4 vCPU)" for g in GROUPS})


def lines(raw):
    return [STAMP.sub("",line).strip() for line in raw.splitlines() if STAMP.match(line)]


def runner_image(raw):
    """Match the image's version, not the unrelated Runner Image Provisioner version."""
    parts = lines(raw)
    values = set()
    for i, line in enumerate(parts[:-1]):
        image, version = IMAGE.fullmatch(line), VERSION.fullmatch(parts[i+1])
        if image and version:
            values.add(image[1] + "@" + version[1])
    return next(iter(values)) if len(values) == 1 else None


def gate_mode(raw):
    rows = lines(raw)
    docs = any(line.startswith("Documentation-only: ") and line.endswith("; all runtime suites not applicable.")
               for line in rows)
    # Six suites before the x86-64 matrix (#390), seven with it
    full = any(line in rows for line in FULL_GATE)
    receipts = all(f"**Ring 3 isolation ({cpu} vCPU): PASS — {len(SHARDS)}/{len(SHARDS)} required shards**"
                   in rows for cpu in CPUS)
    if full and receipts and not docs:
        return "full"
    if docs and not full and not receipts:
        return "docs"
    return "unknown"


def classify_unified(run, jobs, gate, net_ok):
    current = latest_jobs(jobs, run["run_attempt"])
    active = {name for name,j in current.items() if j.get("conclusion") != "skipped"}
    # A successful run and both real required contexts are essential.
    common = run.get("status") == "completed" and run.get("conclusion") == "success"
    common &= all(j.get("status") == "completed" and j.get("conclusion") in {"success","skipped"}
                  for j in current.values())
    common &= LIGHT <= active
    if gate == "docs":
        return common and run["event"] == "pull_request" and active == LIGHT and not net_ok
    if gate == "full":
        # Optimized rollout requires actual producer reuse. Fallback does not prove savings.
        return common and net_ok and expected_jobs(True) <= active
    return False


def fetch_net(repo, run):
    data = api(f"repos/{repo}/actions/runs/{run['id']}/artifacts?name=net-matrix-report",512*1024)
    artifacts = [a for a in data["artifacts"] if a.get("name") == "net-matrix-report" and
                 not a.get("expired") and type(a.get("id")) is int and
                 0 < a.get("size_in_bytes",0) <= 2*MAX_METRICS]
    if len(artifacts) != 1:
        return None
    raw = api(f"repos/{repo}/actions/artifacts/{artifacts[0]['id']}/zip",2*MAX_METRICS,True)
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        members = archive.infolist()
        if (len(members)!=1 or members[0].filename!="net-matrix-report.md"
                or members[0].file_size>MAX_METRICS):
            return None
        text = archive.read(members[0]).decode("utf-8")
    rev = re.findall(r"(?m)^- Tested checkout revision: `([a-f0-9]{40})`$",text)
    if len(rev)!=1:
        return None
    if run["event"] != "pull_request" and rev[0] != run["head_sha"]:
        return None
    with tempfile.TemporaryDirectory() as d:
        path=Path(d)/"net-matrix-report.md"
        path.write_text(text)
        return rev[0] if net_evidence(path,rev[0],run["id"],run["run_attempt"]) else None


def fetch_nightly(repo, run, jobs):
    # A main-only scheduled/manual success must actually produce the
    # expected numeric evidence artifact, not just skip the report job.
    if run["event"] not in {"schedule","workflow_dispatch"} or run.get("head_branch")!="main":
        return False
    reports=[j for j in jobs if j["name"]==REPORT]
    if not reports:
        return False
    latest=max(reports,key=lambda j:j["run_attempt"])
    if latest.get("status")!="completed" or latest.get("conclusion")!="success":
        return False
    name=f"kos-nightly-metrics-attempt-{run['run_attempt']}"
    data=api(f"repos/{repo}/actions/runs/{run['id']}/artifacts?name={name}",512*1024)
    matches=[a for a in data["artifacts"] if a.get("name")==name and a.get("expired") is False
             and type(a.get("id")) is int and 0<a.get("size_in_bytes",0)<=2*MAX_METRICS]
    if len(matches)!=1:
        return False
    raw=api(f"repos/{repo}/actions/artifacts/{matches[0]['id']}/zip",2*MAX_METRICS,True)
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        members=archive.infolist()
        if len(members)!=2 or {n.filename for n in members}!={"metrics.json","summary.md"} or any(
                n.file_size>MAX_METRICS for n in members):
            return False
        record=json.loads(archive.read("metrics.json"),object_pairs_hook=unique_object)
    if not isinstance(record,dict):
        return False
    validated=validate_history(record,run,record.get("plan"))
    return bool(validated and validated["coverage_ok"] and validated["net_ok"] and not validated["regression"])


def collect_run(repo, run_id):
    run=api(f"repos/{repo}/actions/runs/{run_id}",512*1024)
    if (run["id"]!=run_id or not SHA.fullmatch(str(run.get("head_sha")))
            or run.get("name") not in LEGACY or run.get("status")!="completed"
            or run.get("event") not in {"pull_request","push","schedule","workflow_dispatch"}):
        raise ValueError(f"Run {run_id} is not a completed applicable CI workflow")
    jobs=list_jobs(repo,run_id)
    current=latest_jobs(jobs,run["run_attempt"])
    def read(job):
        raw=None
        if job.get("conclusion")!="skipped":
            try:
                raw=api(f"repos/{repo}/actions/jobs/{job['id']}/logs",MAX_LOG,True).decode("utf-8","replace")
            except (OSError,ValueError,subprocess.SubprocessError):
                pass
        # #457 annotation classifier is present after the upstream merge.
        kwargs={}
        if ("annotations" in inspect.signature(summarize_job).parameters and
                job.get("conclusion") in {"cancelled","timed_out","failure"}):
            try:
                raw_annotations=api(f"repos/{repo}/check-runs/{job['id']}/annotations",512*1024)
                kwargs["annotations"]=[a.get("message") for a in raw_annotations if isinstance(a,dict)]
            except (OSError,ValueError,TypeError,subprocess.SubprocessError):
                pass
        result=summarize_job(job,run,raw,**kwargs)
        result["runner_image"]=runner_image(raw) if raw else None
        result["gate_mode"]=gate_mode(raw) if raw and job["name"]=="CI coverage" else None
        return result
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        results=list(pool.map(read,jobs))
    unified = "CI coverage" in current
    mode="legacy"
    verified=None; revision=None; tree=None; nightly_ok=False
    if unified:
        gates=[r for r in results if r["id"]==current["CI coverage"]["id"]]
        mode=gates[0]["gate_mode"] if len(gates)==1 else "unknown"
        if mode=="full":
            try:
                revision=fetch_net(repo,run)
                if revision:
                    obj=api(f"repos/{repo}/git/commits/{revision}",512*1024)
                    if obj.get("sha")==revision and SHA.fullmatch(str(obj.get("tree",{}).get("sha"))):
                        tree=obj["tree"]["sha"]
            except (OSError,ValueError,KeyError,zipfile.BadZipFile,subprocess.SubprocessError):
                pass
        verified=classify_unified(run,jobs,mode,revision is not None)
        if verified and mode=="full":
            try:
                nightly_ok=fetch_nightly(repo,run,jobs)
            except (OSError,ValueError,TypeError,KeyError,zipfile.BadZipFile,subprocess.SubprocessError):
                nightly_ok=False
    return {"id":run_id,"head_sha":run["head_sha"],"name":run["name"],"event":run["event"],
            "head_branch_main":run.get("head_branch")=="main","conclusion":run.get("conclusion"),
            "attempt":run["run_attempt"],"created_at":run.get("created_at"),"updated_at":run.get("updated_at"),
            "jobs":results,"rollout":{"mode":mode,"verified":verified,"revision":revision,"tree":tree,"nightly_ok":nightly_ok}}


def protection(repo):
    data=api(f"repos/{repo}/branches/main/protection/required_status_checks",512*1024)
    rules=api(f"repos/{repo}/rules/branches/main",512*1024)
    contexts={c for c in data.get("contexts",[]) if isinstance(c,str)}
    checks={c.get("context"):c.get("app_id") for c in data.get("checks",[])}
    rule_contexts={c.get("context") for r in rules if r.get("type")=="required_status_checks"
                   for c in r.get("parameters",{}).get("required_status_checks",[])}
    return {"required_contexts":sorted(c for c in contexts|set(checks) if c in BRIDGES),
            "unchanged":contexts|set(checks)==BRIDGES and all(checks.get(c)==15368 for c in BRIDGES)
                        and data.get("strict") is False and not rule_contexts,
            "strict":data.get("strict"),"extra_required_count":len((contexts|set(checks)|rule_contexts)-BRIDGES)}


def read_snapshot(path):
    if path.stat().st_size>64*1024*1024:
        raise ValueError("metrics snapshot too large")
    data=json.loads(path.read_text(),object_pairs_hook=unique_object)
    if data.get("schema")!=1 or not isinstance(data.get("runs"),list):
        raise ValueError("unsupported metrics snapshot")
    return data


def cohort_metrics(runs, first):
    jobs=[j for r in runs for j in r["jobs"] if not first or j.get("attempt")==1]
    executed=[j for j in jobs if j.get("conclusion")!="skipped"]
    durations=[j.get("runner_seconds") for j in executed]
    created=[r.get("created_at") for r in runs]
    end=[j.get("completed_at") for j in executed]
    duration=seconds(min(created),max(end)) if created and end and all(created+end) else None
    graph=[j for j in executed if j["name"]!=REPORT]
    graph_ends=[j.get("completed_at") for j in graph]
    graph_spans=[j.get("runner_seconds") for j in graph]
    graph_duration=seconds(min(created),max(graph_ends)) if created and graph_ends and all(created+graph_ends) else None
    logs=[j["log"] for j in executed if j.get("log") is not None]
    apt=[l["apt_fetch_reported_bytes"] for l in logs if l.get("apt_fetch_reported_bytes") is not None]
    dep=[m for l in logs for m in l.get("dependency_cache",[])]
    old_cache=sum(l.get("apt_cache_restores",0) for l in logs) if not dep else None
    comp=[l["compiler_stats"] for l in logs if l.get("compiler_stats") is not None]
    restores=[l["compiler_restore"] for l in logs if l.get("compiler_restore") and
              l["compiler_restore"]["outcome"]=="success"]
    comp_hits=sum(m["direct_cache_hit"]+m["preprocessed_cache_hit"] for m in comp)
    comp_misses=sum(m["cache_miss"] for m in comp)
    restore_mode=("warm" if restores and all(m["matched"] for m in restores) else
                  "cold" if restores and not any(m["matched"] for m in restores) else
                  "mixed" if restores else "unknown")
    apt_mode=("warm" if any(m["outcome"]=="hit" for m in dep) and not any(m["outcome"]=="miss" for m in dep)
              else "cold" if dep and not any(m["outcome"]=="hit" for m in dep) and any(m["outcome"]=="miss" for m in dep)
              else "mixed" if dep and any(m["outcome"] in {"hit","miss"} for m in dep)
              else "warm-old" if old_cache else "unknown")
    cache_profiles_verified = CACHE_JOBS <= {
        j["name"] for j in executed if j.get("log") and j["log"].get("compiler_restore")
        and j["log"]["compiler_restore"]["outcome"]=="success" and j["log"].get("compiler_stats")
    }
    counts=Counter(j.get("conclusion") if j.get("conclusion") in CONCLUSIONS else "unknown"
                   for j in executed)
    causes=Counter(j.get("cause") if j.get("cause") in CAUSES else "unknown"
                   for j in executed if j.get("conclusion") in {"cancelled","timed_out"})
    net=[l.get("net_stages") for l in logs if l.get("net_stages")]
    image_set=sorted({j["runner_image"] for j in graph if j.get("runner_image")})
    complete_images=bool(graph) and all(j.get("runner_image") for j in graph)
    # Historic snapshots retain their original verified verdict for the table,
    # but must not stand in for acceptance of the expanded current job graph.
    current_graph=expected_jobs(True) <= {
        j["name"] for j in graph if j.get("status")=="completed" and j.get("conclusion")=="success"
    }
    return {"current_graph":current_graph,"jobs":len(executed),"runner_min":sum(durations)/60 if durations and all(v is not None for v in durations) else None,
            "wall_min":duration/60 if duration is not None else None,
            "graph_wall_min":graph_duration/60 if graph_duration is not None else None,
            "graph_runner_min":sum(graph_spans)/60 if graph_spans and all(v is not None for v in graph_spans) else None,
            "graph_jobs":len(graph),"graph_log_jobs":sum(j.get("log") is not None for j in graph),
            "apt_mb":sum(apt)/1e6 if apt else None,"apt_jobs":len(apt),"log_jobs":len(logs),
            "apt_mode":apt_mode,"compiler_mode":restore_mode,"compiler_hits":comp_hits,
            "compiler_misses":comp_misses,"compiler_restore_jobs":len(restores),
            "cache_profiles_verified":cache_profiles_verified,
            "counts":dict(counts),"cancel_causes":dict(causes),"net":net,"images":image_set if complete_images else [],
            "success":bool(executed) and all(j.get("conclusion")=="success" and j.get("status")=="completed" for j in executed)}


def cohorts(data):
    groups=defaultdict(list)
    for r in data["runs"]:
        mode=r.get("rollout",{}).get("mode","legacy")
        groups[(r["head_sha"],r["event"],r["id"] if mode!="legacy" else 0)].append(r)
    result=[]
    for (sha,event,uni),runs in sorted(groups.items(),key=lambda x:min(r["created_at"] for r in x[1])):
        mode=runs[0].get("rollout",{}).get("mode","legacy")
        first=cohort_metrics(runs,True); all_attempts=cohort_metrics(runs,False)
        if mode=="legacy":
            coverage=({r["name"] for r in runs}==LEGACY and len(runs)==len(LEGACY)
                      and first["success"] and [59,59] in first["net"])
        else:
            coverage=len(runs)==1 and runs[0]["rollout"]["verified"] is True
        result.append({"sha":sha,"event":event,"ids":[r["id"] for r in runs],"mode":mode,
                       "verified":coverage,"first":first,"all":all_attempts,
                       "main":all(r.get("head_branch_main") is True for r in runs),
                       "tree":runs[0].get("rollout",{}).get("tree"),
                       "nightly_ok":runs[0].get("rollout",{}).get("nightly_ok") is True,
                       "attempt_one":all(r.get("attempt")==1 for r in runs)})
    return result


def compare(rows):
    # Same exact tested tree + runner image set, real first attempts with complete coverage.
    groups=defaultdict(list)
    for r in rows:
        f=r["first"]
        if (r["mode"]=="full" and r["verified"] and r["attempt_one"] and f["success"]
                and f["current_graph"] and f["images"] and r["tree"] and f["compiler_mode"] in {"cold","warm"}
                and f["graph_log_jobs"]==f["graph_jobs"] and f["cache_profiles_verified"]
                and f["graph_wall_min"] is not None and f["graph_runner_min"] is not None):
            groups[(r["tree"],tuple(f["images"]))].append(r)
    valid=[]
    for key,rs in groups.items():
        modes={r["first"]["compiler_mode"] for r in rs}
        if len(rs)>=3 and modes=={"cold","warm"}:
            valid.append((key,rs))
    return valid


def fmt(v):
    return "n/d" if v is None else f"{v:.1f}"


def render(rows, branch):
    table=["# CI rollout evidence (#466)","",
           "Historical cohorts are observational, not controlled identical-source experiments. First attempt and all attempts are separate. Controlled comparison uses the full test graph excluding the additional nightly reporting job; whole-run costs remain in the table.",
           "", "| HEAD / run IDs | Plan | Verified | Jobs 1st/all | Wall min 1st/all | Runner min 1st/all | APT MB 1st (logs) | Cache APT / C++ | Cancelled 1st/all |",
           "|---|---|---|---:|---:|---:|---:|---|---:|"]
    for row in rows:
        f,a=row["first"],row["all"]
        cancel=lambda m: m["counts"].get("cancelled",0)+m["counts"].get("timed_out",0)
        table.append(f"| {row['sha'][:12]} / {','.join(map(str,row['ids']))} | {row['mode']} | "
                     f"{'yes' if row['verified'] else 'no/incomplete'} | {f['jobs']}/{a['jobs']} | "
                     f"{fmt(f['wall_min'])}/{fmt(a['wall_min'])} | {fmt(f['runner_min'])}/{fmt(a['runner_min'])} | "
                     f"{fmt(f['apt_mb'])} ({f['apt_jobs']}) | {f['apt_mode']} / {f['compiler_mode']} | {cancel(f)}/{cancel(a)} |")
    for row in rows:
        if row["all"].get("cancel_causes"):
            table.append(f"- {row['sha'][:12]} cancellations by observed cause (all attempts): {json.dumps(row['all']['cancel_causes'],sort_keys=True)}")
    docs=any(r["verified"] and r["mode"]=="docs" for r in rows)
    full_rows=[r for r in rows if r["verified"] and r["mode"]=="full" and r["all"]["current_graph"]]
    pr=any(r["event"]=="pull_request" for r in full_rows)
    main=any(r["main"] and r["event"] in {"push","schedule","workflow_dispatch"} for r in full_rows)
    scheduled=any(r["nightly_ok"] and r["main"] and r["event"]=="schedule" for r in full_rows)
    manual=any(r["nightly_ok"] and r["main"] and r["event"]=="workflow_dispatch" for r in full_rows)
    groups=compare(rows)
    table += ["",f"- Full optimized PR (current graph): {'verified' if pr else 'pending'}.",
              f"- Full optimized main (current graph): {'verified' if main else 'pending'}.",
              f"- Docs-only PR (four light runner jobs): {'verified' if docs else 'pending'}.",
              f"- Scheduled/dispatch main nightly evidence (current graph): {'verified' if scheduled else 'pending'} / {'verified' if manual else 'pending'}.",
              f"- Same-tree/runner-image cold+warm cohorts with ≥3 observations: {len(groups)}.",
              f"- Main branch required contexts unchanged: {'yes' if branch and branch.get('unchanged') else 'not verified / changed'}."]
    for (tree,images),rs in groups:
        table += ["",f"### Tree {tree[:12]} / {', '.join(images)} — events {', '.join(sorted({r['event'] for r in rs}))}"]
        for mode in ("cold","warm"):
            cohort=[r["first"] for r in rs if r["first"]["compiler_mode"]==mode]
            for field in ("graph_wall_min","graph_runner_min","apt_mb"):
                vals=[r[field] for r in cohort if r[field] is not None]; s=stats(vals)
                table.append(f"- {mode} {field}: n={s['n']}, p50 {fmt(s['p50'])}, p95 {fmt(s['p95'])}, range {fmt(min(vals) if vals else None)}–{fmt(max(vals) if vals else None)}")
            hits=sum(r["compiler_hits"] for r in cohort); misses=sum(r["compiler_misses"] for r in cohort)
            table.append(f"- {mode} compiler hits/misses: {hits}/{misses}.")
        max_wall=max(r["first"]["graph_wall_min"] for r in rs)
        table.append(f"- 25 min upper target: {'all comparable runs within target' if max_wall<=25 else 'not met in every run; inspect critical path and queue/shards'} (max {max_wall:.1f} min).")
    ready=bool(docs and pr and main and scheduled and manual and groups and branch and branch.get("unchanged"))
    table += ["",f"**Evidence completeness: {'READY FOR HUMAN REVIEW' if ready else 'PENDING — do not close #466 or #456'}**",
              "No guarantee of billing savings, physical hardware, or secret absence follows from these numeric records. Missing telemetry is unknown; historical fetched APT bytes include completed metadata downloads, not cache transfers.",
              "The security/rollback and failure-injection review in ci-rollout.md remains required."]
    return "\n".join(table),ready


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    sub=parser.add_subparsers(dest="action",required=True)
    c=sub.add_parser("collect");c.add_argument("--repo",required=True);c.add_argument("--output",type=Path,required=True);c.add_argument("run_ids",type=int,nargs="+")
    r=sub.add_parser("report");r.add_argument("files",type=Path,nargs="+");r.add_argument("--require-final",action="store_true")
    args=parser.parse_args()
    try:
        if args.action=="collect":
            if (not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+",args.repo)
                    or len(args.run_ids)>MAX_RUNS or len(set(args.run_ids))!=len(args.run_ids)
                    or any(i<=0 for i in args.run_ids)):
                raise ValueError("invalid run selection")
            runs=[collect_run(args.repo,i) for i in args.run_ids]
            try:
                branch=protection(args.repo)
            except (OSError,ValueError,KeyError,subprocess.SubprocessError):
                branch=None
            args.output.write_text(json.dumps({"schema":1,"repository":args.repo,"runs":runs,"protection":branch},indent=2)+"\n")
            return 0
        data=[read_snapshot(p) for p in args.files]
        if len({d["repository"] for d in data})!=1:
            raise ValueError("snapshots from different repositories")
        runs={}
        for d in data:
            for run in d["runs"]:
                if run["id"] in runs:
                    raise ValueError("duplicate run in snapshots")
                runs[run["id"]]=run
        branch=next((d["protection"] for d in reversed(data) if "protection" in d),None)
        summary,ready=render(cohorts({"runs":list(runs.values())}),branch)
        print(summary)
        return 1 if args.require_final and not ready else 0
    except (OSError,ValueError,KeyError,TypeError,subprocess.SubprocessError):
        print("CI rollout could not verify the selected evidence.",file=sys.stderr)
        return 2


if __name__=="__main__":
    sys.exit(main())
