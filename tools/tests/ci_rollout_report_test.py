#!/usr/bin/env python3
"""Offline tests for rollout evidence: failed coverage must never become ready."""
import copy
import contextlib
import io
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[2]
sys.path.insert(0,str(ROOT/"tools"))
import ci_rollout_report as audit

SHA="a"*40
TREE="b"*40
STAMP="2026-12-24T02:23:01.1234567Z "
RUN={"id":123,"run_attempt":1,"head_sha":SHA,"event":"pull_request",
     "status":"completed","conclusion":"success"}
FULL="\n".join(STAMP+line for line in [
    "All six runtime suites succeeded; validating Ring 3 receipts next.",
    "**Ring 3 isolation (1 vCPU): PASS — 5/5 required shards**",
    "**Ring 3 isolation (4 vCPU): PASS — 5/5 required shards**"])
DOCS=STAMP+"Documentation-only: checked diff; all runtime suites not applicable."


def jobs(names):
    return [{"id":i+1,"name":name,"status":"completed","conclusion":"success","run_attempt":1,
             "started_at":"2026-12-24T02:24:00Z","completed_at":"2026-12-24T02:34:00Z","steps":[]}
            for i,name in enumerate(sorted(names))]


def row(run_id=123,mode="full",cache="warm",event="pull_request",main=False,nightly=False):
    f={"current_graph":True,"jobs":35,"wall_min":18.0,"runner_min":200.0,"log_jobs":35,
       "graph_wall_min":18.0,"graph_runner_min":200.0,"graph_jobs":35,"graph_log_jobs":35,
       "apt_mb":37.0,"apt_jobs":28,"apt_mode":"warm","compiler_mode":cache,
       "compiler_hits":999,"compiler_misses":1,"compiler_restore_jobs":29,
       "cache_profiles_verified":True,"counts":{"success":35},"net":[[59,59]],
       "images":["ubuntu-24.04@20261129.29.1"],"success":True}
    return {"sha":SHA,"event":event,"ids":[run_id],"mode":mode,"verified":True,
            "first":f,"all":copy.deepcopy(f),"main":main,"tree":TREE,"nightly_ok":nightly,
            "attempt_one":True}


class Rollout(unittest.TestCase):
    def test_exact_runner_images(self):
        raw="\n".join(STAMP+x for x in ["Version: 20261111.635","Image: ubuntu-24.04","Version: 20261129.29.1"])
        self.assertEqual(audit.runner_image(raw),"ubuntu-24.04@20261129.29.1")
        self.assertIsNone(audit.runner_image("Image: ubuntu-24.04\nVersion: 20261129.29.1"))
        self.assertIsNone(audit.runner_image(raw+"\n"+STAMP+"Image: ubuntu-22.04\n"+STAMP+"Version: 20261201.1"))
        self.assertIsNone(audit.runner_image(STAMP+"Version: 20261111.635"))

    def test_full_docs_and_partial_gate(self):
        self.assertEqual(audit.gate_mode(FULL),"full")
        seven=FULL.replace("All six runtime suites succeeded; validating Ring 3 receipts next.",
                           "All seven runtime suites succeeded; validating Ring 3 receipts and the architecture matrix next.")
        self.assertEqual(audit.gate_mode(seven),"full")
        self.assertEqual(audit.gate_mode(DOCS),"docs")
        self.assertEqual(audit.gate_mode(FULL.splitlines()[0]),"unknown")
        self.assertEqual(audit.gate_mode(FULL+"\n"+DOCS),"unknown")
        self.assertEqual(audit.gate_mode(FULL.replace("4 vCPU","2 vCPU")),"unknown")

    def test_missing_failed_cancelled_matrix_blocks(self):
        rows=jobs(audit.expected_jobs(True))
        self.assertTrue(audit.classify_unified(RUN,rows,"full",True))
        self.assertFalse(audit.classify_unified(RUN,rows[:-1],"full",True))
        self.assertFalse(audit.classify_unified(RUN,rows,"full",False))
        for state in ("failure","cancelled","skipped","timed_out"):
            defective=copy.deepcopy(rows);defective[0]["conclusion"]=state
            self.assertFalse(audit.classify_unified(RUN,defective,"full",True))
        self.assertFalse(audit.classify_unified(dict(RUN,conclusion="failure"),rows,"full",True))

    def test_lan_split_preserves_targets_and_cache_profile(self):
        workflow = (ROOT/".github/workflows/portcheck.yml").read_text()
        network = workflow.split("  normal-image:",1)[1].split("  normal-console:",1)[0]
        console = workflow.split("  normal-console:",1)[1].split("  help-without-portcheck:",1)[0]
        self.assertIn("needs: prepare-dependencies",network)
        self.assertIn("needs: prepare-dependencies",console)
        self.assertIn("sudo unshare --net",network)
        self.assertIn("sudo unshare --net",console)
        for target in ("portcheck-test","ring3-browser-offline-test"):
            self.assertIn("--target portcheck-test ring3-browser-offline-test",network)
            self.assertNotIn(target,console)
        for target in ("ring3-kcurses-top-test","ring3-help-test"):
            self.assertIn("--target ring3-kcurses-top-test ring3-help-test",console)
            self.assertNotIn(target,network)
        self.assertIn("profile: lan-normal",network)
        self.assertIn("profile: lan-console",console)
        self.assertIn("name: ci-evidence-lan-console",console)
        self.assertIn("lan / normal-console",audit.CACHE_JOBS)
        self.assertIn("renderer / page-fetch",audit.CACHE_JOBS)
        self.assertEqual(len(audit.CACHE_JOBS),32)
        rows=jobs(audit.expected_jobs(True))
        self.assertFalse(audit.classify_unified(RUN,[j for j in rows
                        if j["name"]!="lan / normal-console"],"full",True))

    def test_renderer_new_jobs_and_budget_cache_are_required(self):
        workflow = (ROOT/".github/workflows/web-renderer.yml").read_text()
        regressions = workflow.split("  regressions:",1)[1].split("  budgets:",1)[0]
        budgets = workflow.split("  budgets:",1)[1].split("  isolated-renderer:",1)[0]
        self.assertIn("web_host_suite.py", regressions)
        self.assertIn("web_deps_check.py", regressions)
        self.assertIn("sudo unshare --net", regressions)
        self.assertIn("browser_budget_test.py", budgets)
        self.assertIn("profile: web-budgets", budgets)
        self.assertIn("renderer / budgets", audit.CACHE_JOBS)
        self.assertNotIn("renderer / regressions", audit.CACHE_JOBS)
        rows=jobs(audit.expected_jobs(True))
        for name in ("renderer / regressions","renderer / budgets"):
            self.assertIn(name,audit.expected_jobs(True))
            self.assertFalse(audit.classify_unified(RUN,[j for j in rows if j["name"]!=name],"full",True))
            for status in ("failure","cancelled","skipped"):
                edited=[dict(j,conclusion=status) if j["name"]==name else j for j in rows]
                self.assertFalse(audit.classify_unified(RUN,edited,"full",True))

    def test_docs_requires_four_real_jobs_and_pr(self):
        rows=jobs(audit.LIGHT)
        self.assertTrue(audit.classify_unified(RUN,rows,"docs",False))
        self.assertFalse(audit.classify_unified(RUN,rows[:-1],"docs",False))
        extra=dict(rows[0],id=999,name="unexpected heavy job")
        self.assertFalse(audit.classify_unified(RUN,rows+[extra],"docs",False))
        self.assertTrue(audit.classify_unified(RUN,rows+[dict(extra,conclusion="skipped")],"docs",False))
        self.assertFalse(audit.classify_unified(dict(RUN,event="push"),rows,"docs",False))

    def test_actual_net_artifact_identity(self):
        text=f"**Result: PASS**\n- Tested checkout revision: `{SHA}`\n- GitHub Actions run 123, attempt 1; matrix job conclusion: `success`\n- Successful required stages: 59/59. A stage is not a CPU-specific test count.\n"
        b=io.BytesIO()
        with zipfile.ZipFile(b,"w") as archive: archive.writestr("net-matrix-report.md",text)
        meta={"artifacts":[{"id":456,"name":"net-matrix-report","expired":False,"size_in_bytes":len(b.getvalue())}]}
        with patch.object(audit,"api",side_effect=[meta,b.getvalue()]):
            self.assertEqual(audit.fetch_net("owner/repo",RUN),SHA)
        with patch.object(audit,"api",side_effect=[meta,b.getvalue()]):
            self.assertIsNone(audit.fetch_net("owner/repo",dict(RUN,event="push",head_sha="b"*40)))
        with patch.object(audit,"api",return_value={"artifacts":[]}):
            self.assertIsNone(audit.fetch_net("owner/repo",RUN))

    def test_nightly_artifact_requires_real_report_and_identity(self):
        plan="c"*64
        run=dict(RUN,event="schedule",head_branch="main")
        record={"schema":1,"run_id":123,"revision":SHA,"attempt":1,"event":"schedule",
                "plan":plan,"coverage_ok":True,"net_ok":True,"regression":False,
                "metrics":{"latency_seconds":600,"runner_seconds":2000,"cache_hits":300,
                           "cache_misses":100,"cache_jobs":10,"log_jobs":30,"jobs":30,
                           "attempts":30,"cancelled":0,"failed":0,"causes":{},
                           "apt_hits":1,"apt_misses":1,"apt_rejections":0,"apt_restored_bytes":123,
                           "pinned_hits":2,"pinned_misses":0,"pinned_rejections":0}}
        b=io.BytesIO()
        with zipfile.ZipFile(b,"w") as archive:
            archive.writestr("metrics.json",json.dumps(record));archive.writestr("summary.md","summary")
        meta={"artifacts":[{"id":456,"name":"kos-nightly-metrics-attempt-1","expired":False,"size_in_bytes":len(b.getvalue())}]}
        report={"name":audit.REPORT,"status":"completed","conclusion":"success","run_attempt":1}
        with patch.object(audit,"api",side_effect=[meta,b.getvalue()]):
            self.assertTrue(audit.fetch_nightly("owner/repo",run,[report]))
        self.assertFalse(audit.fetch_nightly("owner/repo",run,[dict(report,conclusion="skipped")]))
        with patch.object(audit,"api",side_effect=[meta,b.getvalue()]):
            self.assertFalse(audit.fetch_nightly("owner/repo",dict(run,head_sha="b"*40),[report]))

    def test_branch_policy_read_only(self):
        checked={"contexts":sorted(audit.BRIDGES),"checks":[{"context":n,"app_id":15368} for n in audit.BRIDGES],"strict":False}
        with patch.object(audit,"api",side_effect=[checked,[]]):
            self.assertTrue(audit.protection("owner/repo")["unchanged"])
        with patch.object(audit,"api",side_effect=[dict(checked,strict=True),[]]):
            self.assertFalse(audit.protection("owner/repo")["unchanged"])
        with patch.object(audit,"api",side_effect=[dict(checked,contexts=[]),[]]):
            # GitHub's checks field is still authoritative for the same two names.
            self.assertTrue(audit.protection("owner/repo")["unchanged"])
        with patch.object(audit,"api",side_effect=[checked,[{"type":"required_status_checks","parameters":{"required_status_checks":[{"context":"Other"}]}}]]):
            self.assertFalse(audit.protection("owner/repo")["unchanged"])

    def test_three_same_tree_same_runner_test_graph(self):
        rows=[row(1,cache="cold"),row(2),row(3)]
        self.assertEqual(len(audit.compare(rows)),1)
        self.assertEqual(audit.compare(rows[:2]),[])
        # A main push and explicit full dispatch use the same test graph; reporting overhead is excluded.
        changed=copy.deepcopy(rows);changed[0]["event"]="push"
        self.assertEqual(len(audit.compare(changed)),1)
        for field,value in (("tree","c"*40),("attempt_one",False),("verified",False)):
            changed=copy.deepcopy(rows);changed[0][field]=value
            self.assertEqual(audit.compare(changed),[])
        for field,value in (("images",[]),("graph_log_jobs",5),("cache_profiles_verified",False),("compiler_mode","mixed"),("current_graph",False)):
            changed=copy.deepcopy(rows);changed[0]["first"][field]=value
            self.assertEqual(audit.compare(changed),[])

    def test_require_pr_main_docs_and_3_runs(self):
        rows=[row(1,cache="cold"),row(2),row(3),row(4,mode="docs"),row(5,event="push",main=True),
              row(6,event="schedule",main=True,nightly=True),row(7,event="workflow_dispatch",main=True,nightly=True)]
        summary,ready=audit.render(rows,{"unchanged":True})
        self.assertTrue(ready)
        self.assertIn("READY FOR HUMAN REVIEW",summary)
        for missing in (0,3,5,6):
            self.assertFalse(audit.render(rows[:missing]+rows[missing+1:],{"unchanged":True})[1])
        self.assertFalse(audit.render(rows,{"unchanged":False})[1])
        self.assertFalse(audit.render(rows,None)[1])
        # A completed historical nightly cannot validate newly required jobs.
        historical=copy.deepcopy(rows)
        historical[5]["all"]["current_graph"]=False
        self.assertFalse(audit.render(historical,{"unchanged":True})[1])

    def test_nightly_reporting_overhead_separate(self):
        job={"id":1,"name":"CI coverage","attempt":1,"status":"completed","conclusion":"success",
             "runner_seconds":60.0,"completed_at":"2026-12-24T02:25:00Z","log":None,"runner_image":"ubuntu-24.04@20261129.29.1"}
        report=dict(job,id=2,name=audit.REPORT,runner_seconds=120.0,completed_at="2026-12-24T02:27:00Z")
        metrics=audit.cohort_metrics([{"created_at":"2026-12-24T02:23:00Z","jobs":[job,report]}],True)
        self.assertEqual((metrics["wall_min"],metrics["graph_wall_min"],metrics["runner_min"],metrics["graph_runner_min"]),(4,2,3,1))

    def test_baseline_first_attempts_and_missing_fields(self):
        data=audit.read_snapshot(ROOT/"kernel/docs/ci-baseline-2026-12-24.json")
        rows=audit.cohorts(data)
        self.assertEqual(len(rows),4)
        self.assertEqual([r["first"]["jobs"] for r in rows],[21]*4)
        self.assertEqual([r["verified"] for r in rows],[False,False,False,True])
        self.assertAlmostEqual(rows[-1]["first"]["runner_min"],195.4,places=1)
        self.assertEqual(rows[-1]["first"]["apt_mb"],258.0)
        self.assertFalse(audit.render(rows,{"unchanged":True})[1])
        records=copy.deepcopy(data["runs"][:1]);records[0]["jobs"][0]["runner_seconds"]=None
        self.assertIsNone(audit.cohort_metrics(records,True)["runner_min"])

    def test_cli_fails_incomplete_without_fabrication(self):
        args=["ci_rollout_report.py","report",str(ROOT/"kernel/docs/ci-baseline-2026-12-24.json"),"--require-final"]
        with patch.object(sys,"argv",args),contextlib.redirect_stdout(io.StringIO()) as capture:
            self.assertEqual(audit.main(),1)
        self.assertIn("PENDING",capture.getvalue())
        with patch.object(sys,"argv",args[:-1]),contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(audit.main(),0)

    def test_checkout_and_numeric_snapshot_safety(self):
        for workflow in (ROOT/".github/workflows").glob("*.yml"):
            lines=workflow.read_text().splitlines()
            for i,line in enumerate(lines):
                if "uses: actions/checkout@v4" in line:
                    self.assertIn("persist-credentials: false", "\n".join(lines[i+1:i+5]),str(workflow))
        snapshot=(ROOT/"kernel/docs/ci-rollout-intermediate-2026-12-24.json").read_text()
        import re
        for pattern in (r"gh[pousr]_[A-Za-z0-9]{30,}",r"github_pat_[A-Za-z0-9_]{40,}",
                        r"AKIA[A-Z0-9]{16}",r"-----BEGIN (?:RSA |EC |OPENSSH )?PRIVATE KEY-----",
                        r"(?i)authorization:\s*bearer\s+[A-Za-z0-9._-]{20,}"):
            self.assertIsNone(re.search(pattern,snapshot))
        data=json.loads(snapshot)
        self.assertEqual(len(data["runs"]),12)
        self.assertTrue(data["protection"]["unchanged"])
        self.assertEqual(len(audit.cohorts(data)),2)

    def test_duplicate_runs_rejected(self):
        original=str(ROOT/"kernel/docs/ci-baseline-2026-12-24.json")
        with patch.object(sys,"argv",["ci_rollout_report.py","report",original,original]),contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(audit.main(),2)


if __name__=="__main__":
    unittest.main()
