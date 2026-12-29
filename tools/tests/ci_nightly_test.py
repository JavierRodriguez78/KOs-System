#!/usr/bin/env python3
"""Offline nightly graph, identity, report and threshold regressions."""
import contextlib
import copy
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import ci_nightly as nightly
from net_matrix_report import GROUPS, report

SHA = "a" * 40
PLAN = "b" * 64
RUN = {"id": 123, "workflow_id": 45, "run_attempt": 1, "head_sha": SHA,
       "event": "schedule", "head_branch": "main", "created_at": "2026-12-24T02:23:00Z",
       "status":"completed"}
ENV = {"GITHUB_REPOSITORY":"owner/repo","GITHUB_SHA":SHA,"GITHUB_RUN_ID":"123",
       "GITHUB_RUN_ATTEMPT":"1","GITHUB_EVENT_NAME":"schedule","GITHUB_REF":"refs/heads/main",
       "CI_SELECTION_RESULT":"success","CI_SELECTION_MODE":"full",
       "CI_COVERAGE_RESULT":"success","CI_ISOLATION_RESULT":"success"}


def jobs(reuse=True):
    return [{"id":i+1, "name":name, "run_attempt":1, "status":"completed", "conclusion":"success",
             "started_at":"2026-12-24T02:24:00Z","completed_at":"2026-12-24T02:34:00Z",
             "steps":[]} for i,name in enumerate(sorted(nightly.expected_jobs(reuse)))]


def record(seconds=600, runner=2000):
    return {"schema":1,"run_id":123,"revision":SHA,"attempt":1,"event":"schedule",
            "plan":PLAN,"coverage_ok":True,"net_ok":True,"regression":False,
            "metrics":{"latency_seconds":seconds,"runner_seconds":runner,"cache_hits":300,
                       "cache_misses":100,"cache_jobs":10,"log_jobs":30,"jobs":30,
                       "attempts":30,"cancelled":0,"failed":0,"causes":{},
                       "apt_hits":1,"apt_misses":1,"apt_rejections":0,"apt_restored_bytes":123,
                       "pinned_hits":2,"pinned_misses":0,"pinned_rejections":0}}


class Nightly(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.net = self.root / "net.md"
        # Produce actual NET reporting output from all 59 checked fixture rows.
        for group, stages in GROUPS.items():
            directory = self.root / ("network-" + group)
            directory.mkdir()
            (directory/"identity.tsv").write_text(f"1\t{group}\t{SHA}\t123\t1\n")
            (directory/"results.tsv").write_text("profile\tstage\tstatus\texit_code\telapsed_seconds\n" +
                "".join(f"{p}\t{s}\tpass\t0\t1\n" for p,s in stages))
        text, ok = report(self.root, list(GROUPS), SHA, "123", "success", "1", True)
        self.assertTrue(ok)
        self.net.write_text(text)

    def test_graph_complete_both_image_modes(self):
        for reuse in (True,False):
            rows = jobs(reuse)
            self.assertEqual(nightly.verdict(rows,1,reuse,True,True),(True,0,0))
            self.assertEqual(sum("Ring 3 shard" in j["name"] for j in rows),10)
            self.assertEqual(sum("net / Network (" in j["name"] for j in rows),13)

    def test_missing_failed_cancelled_or_skipped_blocks(self):
        self.assertEqual(nightly.verdict(jobs()[:-1],1,True,True,True),(False,1,0))
        for status in ("failure","cancelled","skipped","timed_out",None):
            rows=jobs()
            rows[0]["conclusion"]=status
            self.assertFalse(nightly.verdict(rows,1,True,True,True)[0])
        rows=jobs()
        rows[0]["status"]="in_progress"
        self.assertFalse(nightly.verdict(rows,1,True,True,True)[0])

    def test_lan_console_independently_required(self):
        rows = jobs()
        console = next(j for j in rows if j["name"] == "lan / normal-console")
        others = [j for j in rows if j is not console]
        self.assertIn("lan / normal-image", {j["name"] for j in others})
        self.assertFalse(nightly.verdict(others,1,True,True,True)[0])
        for conclusion in ("failure","cancelled","skipped"):
            self.assertFalse(nightly.verdict(others+[dict(console,conclusion=conclusion)],
                                             1,True,True,True)[0])

    def test_new_renderer_suites_required(self):
        rows = jobs()
        for name in ("renderer / javascript-engine", "renderer / page-fetch",
                     "renderer / regressions", "renderer / budgets"):
            self.assertIn(name, {j["name"] for j in rows})
            self.assertFalse(nightly.verdict([j for j in rows if j["name"] != name],
                                             1,True,True,True)[0])
            for status in ("failure", "cancelled", "skipped"):
                changed = [dict(j, conclusion=status) if j["name"] == name else j for j in rows]
                self.assertFalse(nightly.verdict(changed,1,True,True,True)[0])

    def test_new_unknown_failed_job_blocks(self):
        rows=jobs()+[{"id":999,"name":"New required test","run_attempt":1,
                      "status":"completed","conclusion":"failure"}]
        self.assertFalse(nightly.verdict(rows,1,True,True,True)[0])

    def test_retries_do_not_mask_latest_failure(self):
        rows=jobs()
        retry=dict(rows[0],id=999,run_attempt=2,conclusion="failure")
        self.assertFalse(nightly.verdict(rows+[retry],2,True,True,True)[0])
        self.assertTrue(nightly.verdict(rows+[dict(retry,conclusion="success")],2,True,True,True)[0])
        with self.assertRaises(ValueError):
            nightly.latest_jobs(rows+[retry],1)
        with self.assertRaises(ValueError):
            nightly.latest_jobs(rows+[dict(rows[0],id=998)],1)

    def test_gate_and_net_evidence_required(self):
        self.assertFalse(nightly.verdict(jobs(),1,True,False,True)[0])
        self.assertFalse(nightly.verdict(jobs(),1,True,True,False)[0])

    def test_net_identity_complete_and_stale(self):
        self.assertTrue(nightly.net_evidence(self.net,SHA,123,1))
        self.assertTrue(nightly.net_evidence(self.net,SHA,123,2))
        self.assertFalse(nightly.net_evidence(self.net,"c"*40,123,1))
        self.assertFalse(nightly.net_evidence(self.net,SHA,124,1))
        self.assertFalse(nightly.net_evidence(self.net,SHA,123,0))
        self.assertFalse(nightly.net_evidence(self.root/"missing",SHA,123,1))
        self.net.write_text(self.net.read_text().replace("59/59","58/59"))
        self.assertFalse(nightly.net_evidence(self.net,SHA,123,1))

    def test_net_report_failed_even_if_59_stages(self):
        self.net.write_text(self.net.read_text().replace("**Result: PASS**","**Result: INCOMPLETE / FAIL**"))
        self.assertFalse(nightly.net_evidence(self.net,SHA,123,1))

    def test_numeric_measurement_and_report_job_excluded(self):
        rows=jobs()
        rows.append(dict(rows[0],name=nightly.REPORT,id=999,status="in_progress",completed_at=None))
        data=nightly.measure(rows,RUN,[])
        self.assertEqual(data["latency_seconds"],660)
        self.assertEqual(data["runner_seconds"],len(jobs())*600)
        self.assertEqual(data["cache_jobs"],0)
        self.assertEqual(data["log_jobs"],0)
        self.assertEqual(data["jobs"],len(jobs()))
        rows[0]["completed_at"]=None
        self.assertIsNone(nightly.measure(rows,RUN,[])["latency_seconds"])

    def test_cache_failures_and_known_cause(self):
        rows=jobs()
        rows[0]["conclusion"]="cancelled"
        logs=[{"conclusion":"cancelled","cause":"timeout","log":{"compiler_stats":{
                  "direct_cache_hit":9,"preprocessed_cache_hit":1,"cache_miss":2},
                  "dependency_cache":[{"outcome":"hit","bytes":123},{"outcome":"miss","bytes":0}],
                  "pinned_cache":{"mbedtls":{"outcome":"hit","bytes":456}}}},
              {"conclusion":"failure","cause":"arbitrary_secret","log":None}]
        m=nightly.measure(rows,RUN,logs)
        self.assertEqual((m["cache_hits"],m["cache_misses"],m["cache_jobs"]),(10,2,1))
        self.assertEqual(m["causes"],{"timeout":1,"unknown":1})
        self.assertEqual((m["apt_hits"],m["apt_misses"],m["apt_restored_bytes"],m["pinned_hits"]),(1,1,123,1))
        self.assertNotIn("arbitrary_secret",json.dumps(m))

    def test_history_schema_and_provenance(self):
        data=record()
        self.assertEqual(nightly.validate_history(data,RUN,PLAN),data)
        for key,value in (("revision","c"*40),("run_id",456),("attempt",2),
                          ("event","pull_request"),("plan","c"*64),("coverage_ok",1)):
            self.assertIsNone(nightly.validate_history(dict(data,**{key:value}),RUN,PLAN))
        for key,value in (("runner_seconds",float("nan")),("cache_hits",-1),
                          ("cache_jobs",100),("causes",{"secret":1}),("latency_seconds",True)):
            changed=copy.deepcopy(data);changed["metrics"][key]=value
            self.assertIsNone(nightly.validate_history(changed,RUN,PLAN))

    def test_artifact_is_bounded_and_never_extracted(self):
        def zip_data(extra=False):
            b=io.BytesIO()
            with zipfile.ZipFile(b,"w") as a:
                a.writestr("metrics.json",json.dumps(record()))
                a.writestr("summary.md","summary")
                if extra:
                    a.writestr("../unexpected","bad")
            return b.getvalue()
        artifact={"artifacts":[{"name":"kos-nightly-metrics-attempt-1","expired":False,
                                 "id":456,"size_in_bytes":1000}]}
        with patch.object(nightly,"api",side_effect=[artifact,zip_data()]):
            self.assertEqual(nightly.artifact_metrics("owner/repo",RUN,PLAN),record())
        with patch.object(nightly,"api",side_effect=[artifact,zip_data(True)]):
            self.assertIsNone(nightly.artifact_metrics("owner/repo",RUN,PLAN))

    def test_history_threshold_uses_measured_sample(self):
        self.assertEqual(nightly.regression(record(10000),nightly.baseline([])),[])
        old=[record() for _ in range(7)]
        base=nightly.baseline(old)
        self.assertEqual(base["latency_seconds"],{"n":7,"p50":600,"p95":None})
        self.assertEqual(nightly.regression(record(900),base),[])
        self.assertEqual(nightly.regression(record(901,2601),base),["latency_seconds","runner_seconds"])
        self.assertEqual(nightly.baseline([record()]*20)["latency_seconds"]["p95"],600)
        self.assertEqual(nightly.baseline([dict(record(),attempt=2),dict(record(),coverage_ok=False)])["latency_seconds"]["n"],0)
        self.assertEqual(nightly.regression(dict(record(9999),attempt=2),base),[])

    def test_historical_duplicate_json_rejected(self):
        with self.assertRaises(ValueError):
            json.loads('{"schema":1,"schema":2}',object_pairs_hook=nightly.unique_object)

    def test_pagination_strict(self):
        a,b=jobs()[:2],jobs()[2:4]
        with patch.object(nightly,"api",side_effect=[{"total_count":4,"jobs":a},{"total_count":4,"jobs":b}]):
            self.assertEqual(nightly.list_jobs("owner/repo",123),a+b)
        with patch.object(nightly,"api",side_effect=[{"total_count":4,"jobs":a},{"total_count":4,"jobs":[]}]):
            with self.assertRaises(ValueError):
                nightly.list_jobs("owner/repo",123)

    def invoke(self, rows, env, net=None, run=None, historic=()):
        out=self.root/"output"
        with patch.dict(os.environ,env,clear=True), \
             patch.object(sys,"argv",["ci_nightly.py","--net-report",str(net or self.net),"--output",str(out)]), \
             patch.object(nightly,"api",return_value=run or RUN), \
             patch.object(nightly,"list_jobs",return_value=rows), \
             patch.object(nightly,"read_log",side_effect=lambda _,j,r: nightly.summarize_job(j,r,None)), \
             patch.object(nightly,"history",return_value=list(historic)), \
             patch.object(nightly,"workload",return_value=PLAN), contextlib.redirect_stdout(io.StringIO()) as capture:
            code=nightly.main()
        return code,out,capture.getvalue()

    def test_full_entrypoint_scheduled_manual_and_failure(self):
        for event in ("schedule","workflow_dispatch"):
            rc,out,text=self.invoke(jobs(),dict(ENV,GITHUB_EVENT_NAME=event),run=dict(RUN,event=event))
            self.assertEqual(rc,0)
            self.assertIn("59/59",text)
            self.assertTrue(json.loads((out/"metrics.json").read_text())["coverage_ok"])
        rc,out,text=self.invoke(jobs()[:-1],ENV)
        self.assertEqual(rc,1);self.assertIn("::error::Nightly coverage incomplete",text)
        self.assertFalse(json.loads((out/"metrics.json").read_text())["coverage_ok"])

    def test_entrypoint_blocks_wrong_ref_and_mode(self):
        for env in (dict(ENV,GITHUB_REF="refs/heads/feature"),dict(ENV,GITHUB_EVENT_NAME="pull_request"),
                    dict(ENV,CI_SELECTION_MODE="docs"),dict(ENV,CI_COVERAGE_RESULT="failure"),
                    dict(ENV,CI_ISOLATION_RESULT="cancelled")):
            rc,out,text=self.invoke(jobs(),env)
            self.assertEqual(rc,1)
            self.assertIn("::error::",text)

    def test_entrypoint_regression_after_calibration(self):
        base=[record(100,100)]*7
        rc,out,text=self.invoke(jobs(),ENV,historic=base)
        self.assertEqual(rc,1)
        self.assertIn("duration above historical threshold",text)
        self.assertTrue(json.loads((out/"metrics.json").read_text())["regression"])

    def test_workflow_no_privilege_or_pr_reporting(self):
        text=(ROOT/".github/workflows/ring3.yml").read_text()
        self.assertIn('cron: "23 2 * * *"',text)
        self.assertIn("workflow_dispatch:",text)
        tail=text.split("\n  nightly:",1)[1]
        self.assertIn("github.ref == 'refs/heads/main'",tail)
        self.assertIn("github.event_name == 'schedule' || github.event_name == 'workflow_dispatch'",tail)
        self.assertIn("needs: [selection, coverage, isolation]",tail)
        self.assertIn("actions: read",tail)
        self.assertNotIn("write",tail.replace("overwrite",""))
        self.assertIn("retention-days: 30",tail)


if __name__=="__main__":
    unittest.main()
