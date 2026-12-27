#!/usr/bin/env python3
"""Offline regression for CI metric extraction and exit-status preservation."""
import json
import os
from pathlib import Path
import subprocess
import sys
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
from ci_metrics import parse_log, summarize_job, stats, phase, inherit_causes

STAMP = "2026-12-24T08:03:00.1234567Z "
def log(*lines):
    return "\n".join(STAMP + line for line in lines)

def job(conclusion, step_conclusion, step_name="Install build and emulation tools"):
    return {"id": 42, "name": "Network (driver, 1 and 4 vCPU)", "run_attempt": 1,
            "status": "completed", "conclusion": conclusion, "started_at": "2026-12-24T08:00:02Z",
            "completed_at": "2026-12-24T08:05:02Z",
            "steps": [{"name": step_name, "conclusion": step_conclusion,
                       "started_at": "2026-12-24T08:00:04Z", "completed_at": "2026-12-24T08:05:01Z"},
                      {"name": "Verify test", "conclusion": "skipped"}]}

RUN = {"created_at": "2026-12-24T08:00:00Z"}

class Metrics(unittest.TestCase):
    def test_numeric_only(self):
        r = parse_log(log("Need to get 0 B/212 MB of archives.",
                          "Fetched 12.9 MB in 1s (10.3 MB/s)",
                          "Cache restored successfully",
                          "KOS_CI_BYTES mbedtls 456",
                          "KOS_CI_METRIC build cmake start",
                          "KOS_CI_METRIC build cmake end elapsed_ms=123 rc=0",
                          "##[secret] token=DO_NOT_RETAIN",
                          "KOS_CI_METRIC build token=DO_NOT_RETAIN start",
                          "KOS_CI_METRIC build DO_NOT_RETAIN start",
                          "KOS_CI_METRIC build DO_NOT_RETAIN end elapsed_ms=1 rc=0",
                          "- Successful required stages: 59/59. A stage is not a CPU-specific test count."))
        self.assertEqual(r["apt_requested_bytes"], 0)
        self.assertEqual(r["apt_fetch_reported_bytes"], 12900000)
        self.assertEqual(r["apt_cache_restores"], 1)
        self.assertEqual(r["external_verified_bytes"], {"mbedtls": 456})
        self.assertEqual(r["net_stages"], [59, 59])
        self.assertEqual(r["metrics"], [{"phase":"build","label":"cmake","elapsed_ms":123,"rc":0}])
        self.assertNotIn("DO_NOT_RETAIN", json.dumps(r))

    def test_lan_console_and_web_phase_labels(self):
        for label in ("lan-console", "browser_fetch_test", "js_dom_test",
                      "js_math_test", "js_test262"):
            r = parse_log(log(f"KOS_CI_METRIC test {label} start",
                              f"KOS_CI_METRIC test {label} end elapsed_ms=123 rc=0"))
            self.assertEqual(r["metrics"], [
                {"phase":"test","label":label,"elapsed_ms":123,"rc":0}])

    def test_apt_reused_is_measured_zero(self):
        r = parse_log(log("KOS_APT_REUSED all required tools; no APT network or installation"))
        self.assertEqual(r["apt_requested_bytes"], 0)
        self.assertEqual(r["apt_fetch_reported_bytes"], 0)

    def test_structured_cache_evidence(self):
        r = parse_log(log("KOS_DEP_CACHE hit count=141 bytes=143477098",
                          "KOS_DEP_CACHE rejected count=0 bytes=0",
                          "KOS_DEP_CACHE bypass count=0 bytes=0",
                          "KOS_DEP_AUTH accepted=140 rejected=1",
                          "KOS_PINNED_CACHE mbedtls hit bytes=6552353",
                          "KOS_PINNED_CACHE mozilla-ca rejected bytes=189475",
                          "KOS_DEP_CACHE secret count=1 bytes=7"))
        self.assertEqual(len(r["dependency_cache"]), 3)
        self.assertEqual(r["dependency_cache"][0]["bytes"], 143477098)
        self.assertEqual(r["dependency_auth"], [{"accepted":140,"rejected":1}])
        self.assertEqual(r["pinned_cache"]["mbedtls"], {"outcome":"hit","bytes":6552353})
        self.assertEqual(r["pinned_cache"]["mozilla-ca"]["outcome"], "rejected")
        self.assertNotIn("secret", json.dumps(r))

    def test_compiler_cache_not_apt_and_numeric_only(self):
        r = parse_log(log(
            "KOS_CCACHE_RESTORE elapsed_s=3 outcome=success exact=false matched=1",
            "KOS_CCACHE_STATS direct_cache_hit=11 preprocessed_cache_hit=2 cache_miss=1 cache_size_kibibyte=1234 files_in_cache=21 local_storage_hit=13 local_storage_miss=1",
            "KOS_CCACHE_RESTORE rejected",
            "KOS_CCACHE_STATS direct_cache_hit=SECRET",
            "KOS_CCACHE_RESTORE elapsed_s=5 outcome=SECRET exact=true matched=1"))
        self.assertIsNone(r["apt_requested_bytes"])
        self.assertEqual(r["compiler_stats"]["direct_cache_hit"], 11)
        self.assertTrue(r["compiler_cache_rejected"])
        self.assertEqual(r["compiler_restore"], {"elapsed_s": 3, "outcome": "success", "exact": False, "matched": True})
        self.assertNotIn("SECRET", json.dumps(r))

    def test_image_bundle_metrics_are_numeric_and_profile_bounded(self):
        r = parse_log(log(
            "KOS_IMAGE_BUILT profile=normal elapsed_ms=12000",
            "KOS_IMAGE_SEALED profile=normal bytes=150000000",
            "KOS_IMAGE_REUSED profile=normal bytes=150000000 elapsed_ms=2000",
            "KOS_IMAGE_TRANSFER direction=download raw_bytes=150000000 elapsed_ms=4000",
            "Artifact kos-ring3-images has been successfully uploaded! Final size is 25000000 bytes. Artifact ID is 99",
            "KOS_IMAGE_REUSED profile=SECRET bytes=1 elapsed_ms=1"))
        self.assertEqual(len(r["image_events"]),5)
        self.assertEqual(r["image_events"][4]["compressed_bytes"],25000000)
        self.assertEqual(r["image_events"][2]["elapsed_ms"],2000)
        self.assertNotIn("SECRET",json.dumps(r))

    def test_ring3_shard_metrics_are_numeric_and_bounded(self):
        r = parse_log(log(
            "KOS_RING3_SHARD cpus=4 shard=policy elapsed_ms=600000 steps=15",
            "KOS_RING3_SHARD cpus=1 shard=ide elapsed_ms=700000 steps=10",
            "KOS_RING3_SHARD cpus=2 shard=policy elapsed_ms=100 steps=1",
            "KOS_RING3_SHARD cpus=4 shard=SECRET elapsed_ms=100 steps=1",
            "KOS_RING3_SHARD cpus=4 shard=policy elapsed_ms=0 steps=10",
            "KOS_RING3_SHARD cpus=4 shard=policy elapsed_ms=3600001 steps=10",
            "KOS_CI_METRIC build_test ring3-kcc-bin-test start",
            "KOS_CI_METRIC build_test ring3-kcc-bin-test end elapsed_ms=100 rc=0"))
        self.assertEqual(len(r["ring3_shards"]), 2)
        self.assertEqual(r["ring3_shards"][0], {"cpus":4,"shard":"policy","elapsed_ms":600000,"steps":15})
        self.assertEqual(r["metrics"][0]["label"], "ring3-kcc-bin-test")
        self.assertEqual(phase("Run required Ring 3 shard"), "build_test")
        self.assertNotIn("SECRET",json.dumps(r))

    def test_failure_not_cancelled(self):
        r = summarize_job(job("failure","failure","Verify fault, pointer and ABI probes"), RUN,
                          log("KOS_CI_METRIC build_test cmake start",
                              "KOS_CI_METRIC build_test cmake end elapsed_ms=100 rc=2"))
        self.assertEqual(r["cause"], "step_failure")
        self.assertEqual(r["failed_phases"], ["build_test"])
        self.assertEqual(r["log"]["metrics"][0]["rc"], 2)
        nested = summarize_job(job("failure","failure","Verify fault, pointer and ABI probes"), RUN,
                               log("KOS_CI_METRIC build cmake start",
                                   "KOS_CI_METRIC build cmake end elapsed_ms=21 rc=2"))
        self.assertEqual(nested["failed_phases"], ["build_test","build"])


    def test_cancelled_unknown_cause_and_incomplete(self):
        r = summarize_job(job("cancelled","cancelled","Run bash tools/ci_install_qemu_deps.sh"), RUN,
                          log("KOS_CI_METRIC dependencies apt start", "##[error]The operation was canceled."))
        self.assertEqual(r["failed_phases"], ["dependencies"])
        self.assertEqual(r["cause"], "cancelled_unattributed")
        self.assertEqual(r["log"]["unfinished_metrics"], [{"phase":"dependencies","label":"apt","count":1}])
        self.assertEqual(r["runner_seconds"], 300)
        self.assertEqual(r["step_seconds"]["dependencies"], 297)

    def test_structured_phase_failure_cause(self):
        for cause, phase_name, rc in (("apt_infrastructure","dependencies",124),
                                      ("build_failure","build",2),
                                      ("assertion_failure","test",1),
                                      ("test_timeout","build_test",1),
                                      ("phase_timeout","test",124)):
            r = summarize_job(job("failure","failure"), RUN,
                              log(f"KOS_CI_PROGRESS {phase_name} synthetic elapsed_s=60",
                                  f"KOS_CI_RESULT {phase_name} synthetic outcome={cause} rc={rc}"))
            self.assertEqual(r["cause"], cause)
            self.assertEqual(r["log"]["phase_progress"][0]["elapsed_s"], 60)

    def test_explicit_cause(self):
        self.assertEqual(parse_log(log("##[error]Job has timed out"))["cancellation_hint"], "timeout")
        self.assertEqual(parse_log(log("Cancelling since a higher priority waiting request exists"))["cancellation_hint"], "concurrency")
        self.assertIsNone(parse_log(log("test duration exceeds timeout threshold"))["cancellation_hint"])

    def test_timeout_from_annotation(self):
        # timeout-minutes: the job ends "cancelled" and only the annotation says why.
        canceled = log("KOS_CI_METRIC dependencies apt start", "##[error]The operation was canceled.")
        j = job("cancelled", "cancelled")
        timed = summarize_job(j, RUN, canceled, ["The job has exceeded the maximum execution time of 35m0s"])
        self.assertEqual(timed["cause"], "timeout")
        self.assertNotIn("35m0s", json.dumps(timed))
        queued = summarize_job(j, RUN, canceled, ["Canceling since a higher priority waiting request for 'x' exists"])
        self.assertEqual(queued["cause"], "concurrency")
        unrelated = summarize_job(j, RUN, canceled, ["Node.js 20 is deprecated.", None])
        self.assertEqual(unrelated["cause"], "cancelled_unattributed")
        self.assertEqual(summarize_job(j, RUN, None, None)["cause"], "cancelled_unattributed")
        # A later generic line does not hide an explicit reason in the log.
        self.assertEqual(parse_log(log("##[error]Job has timed out",
                                       "##[error]The operation was canceled."))["cancellation_hint"], "timeout")

    def test_carried_over_copy_inherits_cause(self):
        j = job("cancelled", "cancelled")
        original = summarize_job(j, RUN, None, ["The job has exceeded the maximum execution time of 35m0s"])
        copy = summarize_job(dict(j, id=43, run_attempt=2), RUN, None, [])
        other = summarize_job(dict(j, id=44, started_at="2026-12-24T09:00:00Z"), RUN, None, [])
        inherit_causes([copy, original, other])
        self.assertEqual(copy["cause"], "timeout")
        self.assertEqual(other["cause"], "cancelled_unattributed")

    def test_missing_not_zero(self):
        j = job("success","success")
        j["completed_at"] = None
        j["steps"][0]["completed_at"] = None
        r = summarize_job(j, RUN, None)
        self.assertIsNone(r["log"])
        self.assertIsNone(r["runner_seconds"])
        self.assertIsNone(r["step_seconds"]["dependencies"])
        self.assertIn("dependencies",r["incomplete_phases"])
        self.assertIsNone(parse_log("")["apt_requested_bytes"])
        self.assertEqual(stats([10,20,None]), {"n":2,"p50":15,"p95":None})
        self.assertEqual(stats(list(range(1,21)))["p95"],19)
        self.assertEqual(phase("Validate policy and real protected QEMU worker"),"build_test")

    def test_wrapper(self):
        env = dict(os.environ, KOS_CI_METRICS="1")
        env.pop("KOS_CI_EVIDENCE_DIR", None)
        env.pop("KOS_CI_JOB_DEADLINE", None)
        for rc in (0, 7):
            p = subprocess.run([sys.executable, "-B", str(TOOLS/"ci_phase.py"),
                                "test", "synthetic", "--", sys.executable, "-c",
                                f"import sys; sys.exit({rc})"], env=env, capture_output=True, text=True)
            self.assertEqual(p.returncode, rc)
            parsed = parse_log(log(*p.stdout.splitlines()))
            self.assertEqual(parsed["metrics"][0]["rc"], rc)
        # No shell interpolation; the command receives literal argv.
        p = subprocess.run([sys.executable,"-B",str(TOOLS/"ci_phase.py"),"test","literal","--",
                            sys.executable,"-c","import sys; assert sys.argv[1] == '$HOME;false'","$HOME;false"],
                           env=env,capture_output=True,text=True)
        self.assertEqual(p.returncode,0)
        self.assertNotIn("$HOME",p.stdout)

    def test_external_timeout(self):
        env = dict(os.environ, KOS_CI_METRICS="1")
        env.pop("KOS_CI_EVIDENCE_DIR", None)
        env.pop("KOS_CI_JOB_DEADLINE", None)
        p = subprocess.run(["timeout", "0.5s", sys.executable, "-B", str(TOOLS/"ci_phase.py"),
                            "test", "synthetic", "--", sys.executable, "-c", "import time; time.sleep(20)"],
                           env=env,capture_output=True,text=True,timeout=4)
        self.assertEqual(p.returncode,124)
        result=parse_log(log(*p.stdout.splitlines()))
        self.assertEqual(result["unfinished_metrics"], [{"phase":"test","label":"synthetic","count":1}])
        self.assertEqual(result["metrics"],[])

if __name__ == "__main__":
    unittest.main()
