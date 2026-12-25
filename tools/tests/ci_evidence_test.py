#!/usr/bin/env python3
"""Exercise real exit codes, partial evidence, timers and cancellation safely."""
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import ci_evidence as evidence
from ci_metrics import parse_log, summarize_job

STAMP = "2026-12-24T11:00:00.123Z "


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.env = dict(os.environ, KOS_CI_EVIDENCE_DIR=str(self.root), KOS_CI_METRICS="1")
        self.env.pop("KOS_CI_JOB_DEADLINE", None)

    def invoke(self, phase, code, limit="2s", env=None):
        proc = subprocess.run([sys.executable, "-B", str(TOOLS/"ci_phase.py"),
                               phase, "synthetic", "--limit", limit, "--", sys.executable,
                               "-u", "-c", code], env=env or self.env, capture_output=True,
                              text=True, timeout=10)
        parsed = parse_log("\n".join(STAMP + s for s in proc.stdout.splitlines()))
        records = sorted(self.root.glob("*.json"), key=lambda p:p.stat().st_mtime_ns)
        data = json.loads(records[-1].read_text())
        self.assertEqual(data["rc"], proc.returncode)
        self.assertEqual(data["status"], "completed")
        self.assertEqual(parsed["phase_results"][-1]["outcome"], data["outcome"])
        return proc, data

    def test_slow_apt_exhaustion_not_generic_timeout(self):
        proc, data = self.invoke("dependencies", 'import sys; print("KOS_APT_FAILURE phase=infrastructure dependency_download_exhausted"); sys.exit(124)')
        self.assertEqual(proc.returncode,124)
        self.assertEqual(data["outcome"],"apt_infrastructure")
        proc, data = self.invoke("dependencies", 'import sys; print("KOS_APT_FAILURE phase=install dpkg_or_apt"); sys.exit(100)')
        self.assertEqual(data["outcome"],"dependency_install_failure")

    def test_build_error_preserves_log_and_rc(self):
        proc, data = self.invoke("build", 'import sys; print("test.c:1:2: error: invalid fixture"); sys.exit(2)')
        self.assertEqual(proc.returncode,2)
        self.assertEqual(data["outcome"],"build_failure")
        self.assertTrue(any("invalid fixture" in p.read_text() for p in self.root.glob("*.log")))

    def test_qemu_timeout_exception_and_assertion(self):
        proc, data = self.invoke("test", 'raise RuntimeError("Timed out: QMP socket")')
        self.assertEqual(data["outcome"],"test_timeout")
        proc, data = self.invoke("build_test", 'assert False, "fixture regression"')
        self.assertEqual(data["outcome"],"assertion_failure")
        proc, data = self.invoke("test", 'print("guest handled timeout/cancel"); raise SystemExit(1)')
        self.assertEqual(data["outcome"],"test_failure")

    def test_hard_phase_timeout_partial_and_child_group(self):
        pidfile = self.root / "child.pid"
        code = ("import sys,time,subprocess,pathlib;"
                "p=subprocess.Popen([sys.executable,'-c','import time; time.sleep(60)']);"
                f"pathlib.Path({str(pidfile)!r}).write_text(str(p.pid));"
                "print('guest boot reached'); time.sleep(60)")
        proc, data = self.invoke("build_test",code,"0.4s")
        self.assertEqual(proc.returncode,124)
        self.assertEqual(data["outcome"],"phase_timeout")
        pid = int(pidfile.read_text())
        status = Path(f"/proc/{pid}/stat")
        # A reparented zombie is dead; no executing QEMU-like descendant survives.
        if status.exists():
            fields = status.read_text().rsplit(")",1)[1].split()
            self.assertEqual(fields[0],"Z")
        self.assertTrue(any("guest boot reached" in p.read_text() for p in self.root.glob("*.log")))

    def test_child_124_is_not_our_timeout(self):
        proc, data = self.invoke("test", "raise SystemExit(124)")
        self.assertEqual(data["outcome"],"test_failure")

    def test_job_deadline_stops_before_launch(self):
        env = dict(self.env, KOS_CI_JOB_DEADLINE=str(int(time.time())-1))
        proc, data = self.invoke("test", "print('SHOULD_NOT_RUN')",env=env)
        self.assertEqual(proc.returncode,124)
        self.assertNotIn("SHOULD_NOT_RUN",proc.stdout)
        self.assertEqual(data["outcome"],"job_budget_exhausted")

    def test_interrupt_and_only_explicit_concurrency(self):
        proc = subprocess.Popen([sys.executable,"-B",str(TOOLS/"ci_phase.py"),
                                 "test","synthetic","--limit","10s","--",
                                 sys.executable,"-u","-c","import time; print('ready'); time.sleep(60)"],
                                env=self.env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        try:
            lines = []
            while True:
                lines.append(proc.stdout.readline())
                if "ready" in lines[-1]: break
                self.assertTrue(lines[-1])
            proc.send_signal(signal.SIGTERM)
            rest,_ = proc.communicate(timeout=8)
            log = "".join(lines)+rest
            self.assertEqual(proc.returncode,143)
            self.assertIn("outcome=interrupted",log)
            parsed = parse_log("\n".join(STAMP+s for s in log.splitlines()))
            self.assertIsNone(parsed["cancellation_hint"])
            job = {"id":1,"name":"test","conclusion":"cancelled","steps":[]}
            run = {"created_at":None}
            without = summarize_job(job,run,"\n".join(STAMP+s for s in log.splitlines()))
            self.assertEqual(without["cause"],"cancelled_unattributed")
            with_new = summarize_job(job,run,STAMP+"Cancelling since a higher priority waiting request exists\n")
            self.assertEqual(with_new["cause"],"concurrency")
        finally:
            if proc.poll() is None:
                proc.terminate()
                proc.wait(timeout=8)

    def test_actual_normal_image_guard_workflow_command(self):
        # Execute the literal workflow command, not merely bash -n:
        # shell syntax was valid even with the original nested quote bug.
        root = TOOLS.parent
        from ci_ring3_shards import guard_command
        kernel = self.root / "image with spaces.o"
        guard_limit = "1m"
        # Let the real phase supervisor enforce its deadline and finish writing
        # evidence, including SIGTERM/SIGKILL cleanup. The outer test watchdog
        # must not kill it after 10s while its 60s budget is still valid.
        guard_timeout = evidence.duration(guard_limit) + 2 * evidence.GRACE + 4
        command = [sys.executable, "-B", "tools/ci_phase.py", "test", "host-test",
                   "--limit", guard_limit, "--", *guard_command(kernel)]
        for symbol, expected in (("normal_image", 0), ("kos_media_user_begin", 1),
                                 ("kos_ring3_elf_begin", 1)):
            subprocess.run(["cc", "-c", "-x", "c", "-", "-o", str(kernel)],
                           input=f"int {symbol};\n", text=True, check=True)
            result = subprocess.run(command, cwd=root, env=self.env,
                                    capture_output=True, text=True, timeout=guard_timeout)
            self.assertEqual(result.returncode, expected, result.stdout+result.stderr)
            if expected:
                self.assertIn("Test-only images must not be embedded", result.stdout+result.stderr)
        subprocess.run(["strip", "--strip-all", str(kernel)], check=True)
        stripped = subprocess.run(command, cwd=root, env=self.env,
                                  capture_output=True, text=True, timeout=guard_timeout)
        self.assertEqual(stripped.returncode, 1, stripped.stdout+stripped.stderr)
        self.assertIn("Cannot verify a kernel without symbols", stripped.stdout+stripped.stderr)
        kernel.write_text("invalid ELF")
        result = subprocess.run(command, cwd=root, env=self.env,
                                capture_output=True, text=True, timeout=guard_timeout)
        self.assertEqual(result.returncode, 1, result.stdout+result.stderr)
        self.assertNotIn("outcome=pass", result.stdout)

    def test_summary_never_passes_missing_running_or_forged_records(self):
        self.assertIn("No phase records",evidence.summarize(self.root))
        (self.root/"partial.json").write_text(json.dumps({"phase":"test","label":"synthetic",
             "status":"running","outcome":None,"rc":None,"elapsed_ms":500}))
        (self.root/"bad.json").write_text(json.dumps({"phase":"test","label":"|fake|","status":"completed",
             "outcome":"pass","rc":0,"elapsed_ms":1}))
        text=evidence.summarize(self.root)
        self.assertIn("running | incomplete",text)
        self.assertNotIn("|fake|",text)


class TelemetrySerialTests(unittest.TestCase):
    def test_partial_core_row_not_counted_until_newline(self):
        from ring3_cpustat_bin_test import completed_serial_lines, snapshot_rows
        with tempfile.TemporaryDirectory() as work:
            serial = Path(work)/"serial.log"
            serial.write_bytes(b"boot complete\r\ncpustat: seq=13 cpus=1 ticks=99 bg_ticks=0\r\n"
                               b"cpustat-core: seq=13 cpu=0 state=online busy=78 idle=21 bg=0 cpu_pct")
            # This exact tail previously satisfied the row count and then
            # raised KeyError on the unfinished cpu_pct field.
            self.assertIsNone(snapshot_rows(completed_serial_lines(serial), 1, 1, 1))
            with serial.open("ab") as stream:
                stream.write(b"=78.8 bg_pct=0.0\r")
            self.assertIsNone(snapshot_rows(completed_serial_lines(serial), 1, 1, 1))
            with serial.open("ab") as stream:
                stream.write(b"\n")
            rows, cores = snapshot_rows(completed_serial_lines(serial), 1, 1, 1)
            self.assertEqual(len(rows), 1)
            self.assertEqual(cores[0]["cpu_pct"], "78.8")
            self.assertEqual(cores[0]["bg_pct"], "0.0")

    def test_multicore_snapshot_waits_and_does_not_hide_bad_complete_row(self):
        from ring3_cpustat_bin_test import completed_serial_lines, snapshot_rows
        with tempfile.TemporaryDirectory() as work:
            serial = Path(work)/"serial.log"
            serial.write_bytes(b"cpustat: seq=1 cpus=4 ticks=100 bg_ticks=0\n"
                + b"".join(f"cpustat-core: seq=1 cpu={n} state=online busy=1 idle=24 bg=0 cpu_pct=4.0 bg_pct=0.0\n".encode() for n in range(3))
                + b"cpustat-core: seq=1 cpu=3 state=online busy=1 idle=24 bg=0")
            self.assertIsNone(snapshot_rows(completed_serial_lines(serial), 0, 1, 4))
            with serial.open("ab") as stream:
                stream.write(b"\n")
            _, cores = snapshot_rows(completed_serial_lines(serial), 0, 1, 4)
            self.assertEqual(len(cores),4)
            self.assertNotIn("cpu_pct", cores[-1])
            # Completed malformed telemetry must still be rejected by the
            # original field validation rather than silently filtered out.
            with self.assertRaises(KeyError):
                float(cores[-1]["cpu_pct"])



class WorkflowBudgetTests(unittest.TestCase):
    def test_concurrency_scoped_to_same_pr_new_commit_and_evidence(self):
        root=TOOLS.parent / ".github" / "workflows"
        for name in ("ring3","net-integration","portcheck","web-http","web-tls","web-renderer"):
            text=(root / (name+".yml")).read_text()
            self.assertIn("format('pr-{0}', github.event.pull_request.number)", text)
            self.assertIn("format('run-{0}', github.run_id)", text)
            self.assertIn("github.event.action == 'synchronize' && github.run_attempt == 1", text)
            self.assertIn("KOS_CI_JOB_DEADLINE", text)
            self.assertIn("uses: ./.github/actions/ci-evidence", text)
            self.assertNotIn("cancel-in-progress: true", text)
        self.assertIn("Ring 3 isolation ($", (root/"ring3.yml").read_text())
        self.assertIn("kos-net-integration.*/identity.tsv", (root/"net-integration.yml").read_text())


if __name__ == "__main__":
    unittest.main()
