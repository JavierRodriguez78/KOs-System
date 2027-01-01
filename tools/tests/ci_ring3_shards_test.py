#!/usr/bin/env python3
"""Coverage, fail-closed aggregation and rerun checks for the Ring 3 matrix."""
import contextlib
import io
import json
import os
import re
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import ci_ring3_shards as shards

# Independent inventory of the original #462 workflow (572a95f). The
# normal list includes host telemetry and the guest CPU model file test.
BASELINE_NORMAL = """
ring3-policy-test ring3-user-io-test ring3-net-test ring3-monitor-test
ring3-memtest-test ring3-fputest-test ring3-smpbench-test ring3-hardware-test
ring3-ping-test ring3-traceroute-test ring3-kcc-ide-test ring3-kcc-bin-test
ring3-runuser-bin-test ring3-process-bin-test ring3-process-control-test
ring3-sleep-yield-test ring3-net-diag-bin-test ring3-cpustat-bin-test
ring3-cpuload-test ring3-cpumodel-test ring3-cpu-admin-test ring3-gpu-bin-test
ring3-gpu-scene-test telemetry_tests cpu-model-file-test
""".split()
BASELINE_HOST = {
    "user_exec_request_test.cpp", "process_list_format_test.c", "process_control_test.cpp", "user_identity_test.cpp", "account_admin_test.c",
    "sleep_command_test.c", "e1000_stats_test.cpp", "cpustat_test.cpp",
    "cpuload_command_test.c", "sched_stats_test.c", "smp_placement_test.cpp",
}
BASELINE_UNITS = {
    "ci_metrics_test.py", "ci_install_qemu_deps_test.sh", "ci_dependency_cache_test.py",
    "ci_evidence_test.py", "ci_ccache_test.py", "ci_image_bundle_test.py",
}
IDENT = {"revision": "a" * 40, "run_id": "46301", "attempt": 2}


def baseline(cpus):
    result = {("normal", name) for name in BASELINE_NORMAL}
    # #427 adds coverage; never replace any target in the original baseline.
    result.add(("normal", "ring3-presentation-bin-test"))
    result.add(("normal", "ring3-pipe-bin-test"))
    result.add(("normal", "ring3-mqueue-bin-test"))
    result.add(("normal", "ring3-mqueue-payload-test"))

    result.add(("normal", "ring3-whoami-test"))
    result.add(("normal", "ring3-account-admin-test"))
    result.update({("normal", "ring3-clear-test"), ("normal", "ring3-sshd-catalog-test")})
    result.update({("ring3-probes", "ring3-process-test"),
                   ("ring3-probes", "ring3-kcc-graphics-test"),
                   ("ring3-probes", "native-queue-desktop-test"),
                   ("ring3-media", "ring3-media-test")})
    if cpus == 1:
        result.add(("abi", "ring3-syscall-test"))
        result.add(("normal", "ring3-hda-audio-quick-test"))
    else:
        result.update({("normal", "context-menu-test"),
                       ("normal", "ring3-hardware-diagnostics-test")})
    return result


class ShardTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def fake_run(self, cpus, name, reuse, fail=None):
        calls = []
        root = self.root / f"{cpus}-{name}-{reuse}"
        output = root / "receipt" / "receipt.json"

        def execute(kind, label, timeout, command, env):
            calls.append((kind, label, timeout, command, env))
            if fail and fail(kind, label, command):
                raise subprocess.CalledProcessError(1, command)

        with contextlib.redirect_stdout(io.StringIO()):
            shards.run_shard(cpus, name, root / "fresh", self.root / "images", output, reuse,
                             execute=execute, get_identity=lambda: dict(IDENT))
        return json.loads(output.read_text()), calls

    def receipts(self, cpus, reuse=True):
        directory = self.root / str(cpus)
        directory.mkdir()
        for name in shards.SHARDS:
            folder = directory / f"kos-ring3-result-{cpus}-{name}"
            folder.mkdir()
            (folder / "receipt.json").write_text(json.dumps({
                "schema": 1, **IDENT, "cpus": cpus, "shard": name, "reuse": reuse,
                "result": "pass", "steps": shards.required(cpus, name, reuse), "elapsed_ms": 2000,
            }))
        return directory

    def test_exact_target_inventory(self):
        self.assertEqual(shards.CPUS, (1, 4))
        for cpus in shards.CPUS:
            items = [(p, t) for s in shards.SHARDS for p, t, _ in shards.targets(cpus, s)]
            self.assertEqual(set(items), baseline(cpus))
            self.assertEqual(len(items), len(set(items)))
        self.assertEqual({source for _, _, source, _, _ in shards.HOST}, BASELINE_HOST)
        self.assertEqual(set(shards.UNITS), BASELINE_UNITS | {"ci_ring3_shards_test.py", "ci_selection_test.py", "ci_nightly_test.py", "ci_rollout_report_test.py", "arch_matrix_test.py"})

    def test_all_ten_execution_plans_in_both_image_modes(self):
        for reuse in (True, False):
            for cpus in shards.CPUS:
                executed = []
                for name in shards.SHARDS:
                    data, calls = self.fake_run(cpus, name, reuse)
                    self.assertEqual(data["steps"], shards.required(cpus, name, reuse))
                    self.assertTrue(all(c[4]["KOS_QEMU_CPUS"] == str(cpus) for c in calls))
                    cmake = [c for c in calls if c[0] == "build_test"]
                    for kind, label, limit, cmd, env in cmake:
                        profile = Path(cmd[2]).name
                        self.assertEqual(cmd[-2:], ["--target", label])
                        self.assertEqual(env.get("KOS_REQUIRE_SMP_PROBES"), "1" if label == "ring3-process-test" else None)
                        self.assertEqual(env.get("KOS_REQUIRE_ABI_PROBES"), "1" if label == "ring3-syscall-test" else None)
                        executed.append((profile, label))
                    imports = [c for c in calls if "consume" in c[3]]
                    post = [c for c in calls if "verify-local" in c[3]]
                    self.assertEqual([x[3][x[3].index("--profile")+1] for x in imports],
                                     [x[3][x[3].index("--profile")+1] for x in post])
                    self.assertEqual(len(imports), len({p for p, _, _ in shards.targets(cpus, name)
                                                        if p in shards.PROFILES}) if reuse else 0)
                    configs = [c for c in calls if c[0] == "configure" and c[3][0] == "cmake"]
                    for _, _, _, cmd, _ in configs:
                        profile = Path(cmd[4]).name
                        flags = shards.ABI_FLAGS if profile == "abi" else shards.PROFILES[profile]
                        self.assertEqual(set(cmd[5:]), {"-D"+k+"="+v for k,v in flags.items()})
                    host = [c for c in calls if c[0]=="build" and "tools/ci_compile.py" in c[3]]
                    self.assertEqual(len(host), len(BASELINE_HOST) if name=="diagnostics" and cpus==1 else 0)
                    for compile_call in host:
                        self.assertEqual(compile_call[3][-2], "-o")
                        self.assertTrue(Path(compile_call[3][-1]).name.startswith("host-"))
                    self.assertEqual(sum("ci_normal_image_guard.sh" in " ".join(c[3]) for c in calls), 1)
                self.assertEqual(set(executed), baseline(cpus))
                self.assertEqual(len(executed), len(set(executed)))

    def test_failed_target_never_writes_receipt(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.fake_run(1, "ide", True, lambda _, label, __: label=="ring3-kcc-bin-test")
        self.assertFalse((self.root/"1-ide-True/receipt/receipt.json").exists())

    def test_failed_image_verification_never_writes_receipt(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.fake_run(4, "compute", True, lambda _, label, __: label=="image-postcheck")
        self.assertFalse((self.root/"4-compute-True/receipt/receipt.json").exists())

    def test_host_failure_and_guard_do_not_write_receipt(self):
        with self.assertRaises(subprocess.CalledProcessError):
            self.fake_run(1, "diagnostics", True, lambda _, label, __: label=="ring3-host-exec-request")
        with self.assertRaises(subprocess.CalledProcessError):
            self.fake_run(4, "policy", True, lambda _, label, __: label=="host-test")
        self.assertFalse((self.root/"4-policy-True/receipt/receipt.json").exists())
        self.assertFalse((self.root/"1-diagnostics-True/receipt/receipt.json").exists())

    def test_valid_same_run_earlier_attempt_and_both_cpu_profiles(self):
        for cpus in shards.CPUS:
            directory = self.receipts(cpus)
            p = directory / f"kos-ring3-result-{cpus}-ide/receipt.json"
            record = json.loads(p.read_text()); record["attempt"] = 1; p.write_text(json.dumps(record))
            self.assertEqual(len(shards.verify_receipts(directory, cpus, True, IDENT)), 5)

    def test_wrong_identity_future_attempt_failed_skipped_or_incomplete(self):
        directory = self.receipts(1)
        p = directory / "kos-ring3-result-1-policy/receipt.json"
        original = json.loads(p.read_text())
        for patch in ({"revision": "b"*40}, {"run_id":"8"}, {"attempt":3}, {"attempt":True},
                      {"cpus":4}, {"reuse":False}, {"shard":"ide"}, {"result":"failure"},
                      {"result":"cancelled"}, {"result":"skipped"}, {"steps":original["steps"][:-1]},
                      {"steps":original["steps"]+["injected"]}, {"elapsed_ms":True},
                      {"schema":True}, {"extra":1}):
            with self.subTest(patch=patch):
                p.write_text(json.dumps({**original, **patch}))
                with self.assertRaises(ValueError):
                    shards.verify_receipts(directory, 1, True, IDENT)

    def test_missing_extra_and_duplicate_json_are_rejected(self):
        directory = self.receipts(1)
        p = directory / "kos-ring3-result-1-policy/receipt.json"
        original = p.read_text()
        p.unlink()
        with self.assertRaises(ValueError):
            shards.verify_receipts(directory, 1, True, IDENT)
        p.write_text(original)
        (directory/"unexpected").mkdir()
        with self.assertRaises(ValueError):
            shards.verify_receipts(directory, 1, True, IDENT)
        (directory/"unexpected").rmdir()
        p.write_text(original[:-1] + ', "schema": 1}')
        with self.assertRaises(ValueError):
            shards.verify_receipts(directory, 1, True, IDENT)

    def test_bad_file_types_and_oversized_receipt(self):
        directory = self.receipts(4)
        p = directory / "kos-ring3-result-4-policy/receipt.json"
        p.unlink()
        other = self.root/"outside"; other.write_text("outside")
        p.symlink_to(other)
        with self.assertRaises(ValueError):
            shards.verify_receipts(directory, 4, True, IDENT)
        p.unlink()
        p.write_bytes(b"x"*(shards.MAX_RECEIPT+1))
        with self.assertRaises(ValueError):
            shards.verify_receipts(directory, 4, True, IDENT)

    def test_independent_local_image_mode_requires_correct_receipt(self):
        directory = self.receipts(4, reuse=False)
        self.assertEqual(len(shards.verify_receipts(directory, 4, False, IDENT)), 5)
        with self.assertRaises(ValueError):
            shards.verify_receipts(directory, 4, True, IDENT)

    def test_required_actual_workflow_gate(self):
        text = (TOOLS.parent / ".github/workflows/ring3.yml").read_text()
        block = text.split("\n  shards:\n", 1)[1].split("\n  net:\n", 1)[0]
        matrix = block.split("      matrix:\n", 1)[1].split("    env:\n", 1)[0]
        entries = [line.strip() for line in matrix.splitlines()
                   if line.strip() and not line.lstrip().startswith("#")]
        self.assertEqual(entries[0], "include:")
        pairs = []
        for line in entries[1:]:
            match = re.fullmatch(r"- \{cpus: ([14]), shard: ([a-z]+)\}", line)
            self.assertIsNotNone(match, line)
            pairs.append((int(match[1]), match[2]))
        self.assertCountEqual(pairs, [(cpu, shard) for cpu in shards.CPUS
                                     for shard in shards.SHARDS])
        self.assertEqual(pairs, [
            (4, "process"), (1, "process"), (4, "compute"), (1, "compute"),
            (4, "diagnostics"), (4, "ide"), (1, "ide"), (1, "policy"),
            (1, "diagnostics"), (4, "policy"),
        ])
        self.assertEqual(text.count("name: Ring 3 isolation (${{ matrix.cpus }} vCPU)"), 1)
        self.assertIn("needs: coverage", text)
        self.assertIn("if: ${{ always() }}", text)
        self.assertIn("fail-fast: false", text)
        self.assertIn("max-parallel: 8", text)
        self.assertIn("if-no-files-found: error", text)
        self.assertIn("merge-multiple: false", text)
        self.assertIn("pattern: kos-ring3-result-*", text)
        self.assertIn("verify-all --directory", text)
        block = text.split("      - name: Require complete CI coverage", 1)[1]
        script = block.split("        run: |\n", 1)[1]
        # Read only the indented YAML block, not following workflow jobs.
        lines = []
        for line in script.splitlines():
            if line.strip() and not line.startswith(" " * 10):
                break
            lines.append(line[10:])
        script = "\n".join(lines)
        for result in ("success", "failure", "cancelled", "skipped", ""):
            p = subprocess.run(["bash","-ec",script],
                               env=dict(os.environ, COVERAGE_RESULT=result), capture_output=True)
            self.assertEqual(p.returncode == 0, result == "success")

    def test_joint_receipts_prove_common_host_and_all_guest_targets(self):
        one, four = self.receipts(1), self.receipts(4)
        for folder in four.iterdir():
            folder.rename(one/folder.name)
        self.assertEqual(len(shards.verify_receipts(one, 1, True, IDENT, combined=True)), 5)
        self.assertEqual(len(shards.verify_receipts(one, 4, True, IDENT, combined=True)), 5)
        one_diag = one/"kos-ring3-result-1-diagnostics/receipt.json"
        four_diag = one/"kos-ring3-result-4-diagnostics/receipt.json"
        data = json.loads(one_diag.read_text())
        self.assertEqual([x for x in data["steps"] if x.startswith("host:")],
                         ["host:"+h[3] for h in shards.HOST])
        self.assertFalse(any(x.startswith("host:") for x in json.loads(four_diag.read_text())["steps"]))
        data["steps"].remove("host:exec-request")
        one_diag.write_text(json.dumps(data))
        with self.assertRaises(ValueError):
            shards.verify_receipts(one, 1, True, IDENT, combined=True)


if __name__ == "__main__":
    unittest.main()
