#!/usr/bin/env python3
"""Exercise real merge commits and every required job outcome."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import ci_selection as plan


class MergeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.git("init", "-q", "-b", "main")
        self.git("config", "user.name", "CI fixture")
        self.git("config", "user.email", "ci@example.invalid")
        self.git("config", "core.filemode", "true")
        self.put("Readme.md", "old")
        self.put("kernel/docs/guide.md", "old")
        self.put("tools/ci_selection.py", (TOOLS/"ci_selection.py").read_text())
        self.put("kernel/src/test.c", "int main(){}")
        self.commit("base")
        self.base = self.rev()
        self.git("checkout", "-qb", "change")

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.root, stderr=subprocess.DEVNULL)

    def put(self, path, text):
        p = self.root / path
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")
        return p

    def commit(self, msg):
        self.git("add", "-A")
        self.git("commit", "-qm", msg)

    def rev(self):
        return self.git("rev-parse", "HEAD").decode().strip()

    def merge(self):
        self.commit("candidate")
        self.head = self.rev()
        self.git("checkout", "-q", "main")
        self.git("merge", "--no-ff", "-qm", "merge fixture", self.head)
        self.revision = self.rev()
        return plan.classify("pull_request", self.revision, self.base, self.head,
                             command=self.git)[0]

    def test_docs_only_real_merge(self):
        self.put("Readme.md", "Actualización")
        self.put("docs/new.md", "New guide")
        self.put("kernel/docs/guide.md", "New text")
        self.assertEqual(self.merge(), "docs")
        self.assertEqual(plan.classify("push", self.revision, self.base, self.head,
                                       command=self.git)[0], "full")
        self.assertEqual(plan.classify("pull_request", self.revision, self.base, self.head,
                                       base_ref="feature", command=self.git)[0], "full")

    def run_workflow_selection(self, shallow=False):
        root = self.root
        if shallow:
            root = Path(self.temp.name) / "shallow-checkout"
            subprocess.run(["git", "clone", "-q", "--depth", "2", self.root.as_uri(), str(root)],
                           check=True)
        script = (TOOLS.parent / ".github/workflows/ring3.yml").read_text()
        script = script.split("      - id: plan\n", 1)[1].split("        run: |\n", 1)[1].split("\n\n  prepare-dependencies:", 1)[0]
        script = "\n".join(line[10:] for line in script.splitlines())
        with tempfile.TemporaryDirectory() as work:
            output, summary = Path(work)/"output", Path(work)/"summary"
            env = dict(os.environ, GITHUB_EVENT_NAME="pull_request", GITHUB_SHA=self.revision,
                       PR_BASE=self.base, PR_HEAD=self.head, PR_BASE_REF="main", RUNNER_TEMP=work,
                       GITHUB_OUTPUT=str(output), GITHUB_STEP_SUMMARY=str(summary))
            result = subprocess.run(["bash", "-ec", script], cwd=root, env=env, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            return output.read_text().strip()

    def test_actual_selection_on_shallow_merge_and_docs_gate(self):
        self.put("Readme.md", "doc")
        self.assertEqual(self.merge(), "docs")
        self.assertEqual(self.run_workflow_selection(shallow=True), "mode=docs")
        needs = {key: {"result":"skipped"} for key in plan.JOBS}
        needs["selection"] = {"result":"success", "outputs":{"mode":"docs"}}
        env = dict(os.environ, GITHUB_EVENT_NAME="pull_request", GITHUB_SHA=self.revision,
                   PR_BASE=self.base, PR_HEAD=self.head, PR_BASE_REF="main", CI_NEEDS=json.dumps(needs))
        command = [sys.executable, "-B", str(TOOLS/"ci_selection.py"), "gate"]
        self.assertEqual(subprocess.run(command,cwd=self.root,env=env,capture_output=True).returncode, 0)
        self.assertNotEqual(subprocess.run(command,cwd=self.root,env=dict(env,PR_HEAD=self.base),
                                           capture_output=True).returncode, 0)

    def test_actual_selection_without_base_classifier_defaults_full(self):
        self.git("checkout", "-q", "main")
        self.git("rm", "tools/ci_selection.py")
        self.commit("older main without classifier")
        self.base = self.rev()
        self.git("checkout", "-qB", "change")
        self.put("Readme.md", "doc")
        self.assertEqual(self.merge(), "docs")  # pure classification would be light
        self.assertEqual(self.run_workflow_selection(shallow=True), "mode=full")

    def test_classifier_change_forces_full(self):
        self.put("Readme.md", "doc")
        self.put("tools/ci_selection.py", "print(\"docs\")")
        self.assertEqual(self.merge(), "full")
        self.assertEqual(self.run_workflow_selection(), "mode=full")

    def test_mixed_kernel_docs(self):
        self.put("Readme.md", "doc")
        self.put("kernel/src/test.c", "int main(){return 1;}")
        self.assertEqual(self.merge(), "full")

    def test_deleted_doc(self):
        (self.root / "kernel/docs/guide.md").unlink()
        self.assertEqual(self.merge(), "full")

    def test_renamed_doc(self):
        self.git("mv", "kernel/docs/guide.md", "kernel/docs/guide-new.md")
        self.assertEqual(self.merge(), "full")

    def test_exec_bit_changes(self):
        (self.root / "Readme.md").chmod(0o755)
        self.assertEqual(self.merge(), "full")

    def test_symlink_doc(self):
        (self.root / "kernel/docs/link.md").symlink_to("../../Readme.md")
        self.assertEqual(self.merge(), "full")

    def test_invalid_utf8_doc(self):
        (self.root / "Readme.md").write_bytes(b"\xff\0")
        self.assertEqual(self.merge(), "full")

    def test_large_docs_force_full(self):
        for i in range(5):
            self.put(f"docs/large-{i}.md", "a" * plan.MAX_DOC)
        self.assertEqual(self.merge(), "full")

    def test_unknown_markdown_location(self):
        self.put("kernel/user/new.md", "not allowlisted")
        self.assertEqual(self.merge(), "full")

    def test_missing_diff_and_wrong_parents(self):
        self.put("Readme.md", "doc")
        self.assertEqual(self.merge(), "docs")
        for rev, base, head in ((None, self.base, self.head),
                                (self.revision, self.head, self.base),
                                ("f"*40, self.base, self.head)):
            self.assertEqual(plan.classify("pull_request", rev, base, head, command=self.git)[0], "full")

        def missing(*args):
            if args[0] == "diff":
                raise subprocess.CalledProcessError(1, args)
            return self.git(*args)
        self.assertEqual(plan.classify("pull_request", self.revision, self.base, self.head,
                                       command=missing)[0], "full")

    def test_unavailable_or_malformed_diff(self):
        self.put("Readme.md", "doc")
        self.assertEqual(self.merge(), "docs")
        for payload in (b"", b"truncated", b"bogus\0", b"bogus\0Readme.md\0"):
            def malformed(*args):
                return payload if args[0] == "diff" else self.git(*args)
            self.assertEqual(plan.classify("pull_request", self.revision, self.base, self.head,
                                           command=malformed)[0], "full")


class PolicyTests(unittest.TestCase):
    def test_path_catalog_transitive_and_unknown(self):
        # No partial runtime plan: every non-doc path runs all seven suites.
        full = ["kernel/src/foo.cpp", "kernel/user/app.c", "kernel/include/kos/user_syscall.h",
                "kernel/arch/x86/boot.asm", "kernel/cmake/CMakeLists.txt", "Makefile",
                "tools/disk_image.py", "tools/system_bin.py", "tools/tests/example_test.py",
                ".github/actions/qemu-deps/action.yml", ".github/workflows/ring3.yml",
                "kernel/vendor/lwip/UPSTREAM.md", "disk/usr/share/desktop/app.desktop",
                "docker/Dockerfile", "unknown", "tools/new.md", "docs/nested/new.md"]
        for path in full:
            with self.subTest(path=path):
                self.assertIsNone(plan.DOC.fullmatch(path))
        self.assertEqual(plan.SUITES, ("ring3","net","lan","http","tls","renderer","x86_64"))

    def test_result_gate_fail_closed(self):
        for mode in ("full", "docs"):
            for reuse in (True, False):
                expected = {key: ("skipped" if mode == "docs" else "success") for key in plan.JOBS}
                expected["selection"] = "success"
                if not reuse: expected["prepare-images"] = "skipped"
                plan.require_coverage(mode, expected, reuse)
                for key in expected:
                    for status in ("success", "failure", "cancelled", "skipped", ""):
                        if status == expected[key]: continue
                        with self.subTest(mode=mode, key=key, status=status):
                            with self.assertRaises(ValueError):
                                plan.require_coverage(mode, dict(expected, **{key:status}), reuse)
                    with self.assertRaises(ValueError):
                        plan.require_coverage(mode, {k:v for k,v in expected.items() if k != key}, reuse)
        with self.assertRaises(ValueError):
            plan.require_coverage("", {"selection":"success", **dict.fromkeys(plan.JOBS, "success")}, True)

    def test_trigger_and_aggregate_contract(self):
        root = TOOLS.parent / ".github/workflows"
        primary = (root/"ring3.yml").read_text()
        self.assertIn("  pull_request:\n", primary)
        self.assertIn("  push:\n    branches: [main]", primary)
        self.assertNotIn("paths:", primary)
        self.assertIn('git show "$PR_BASE:tools/ci_selection.py"', primary)
        self.assertIn("name: CI coverage", primary)
        self.assertIn("needs: [selection, " + ", ".join(plan.JOBS) + "]", primary)
        self.assertIn("verify-all --directory", primary)
        self.assertIn("needs: coverage\n    if: ${{ always() }}", primary)
        self.assertIn("name: Ring 3 isolation (${{ matrix.cpus }} vCPU)", primary)
        # Reusable workflows have no independent PR or push path exclusions.
        for file in ("net-integration","portcheck","web-http","web-tls","web-renderer","arch-x86_64"):
            text = (root/(file+".yml")).read_text()
            trigger = text.split("on:\n",1)[1].split("permissions:",1)[0]
            self.assertIn("workflow_call:", trigger)
            self.assertIn("workflow_dispatch:", trigger)
            self.assertNotIn("paths:", trigger)
            self.assertNotIn("pull_request", trigger)
            self.assertNotIn("push:", trigger)
            self.assertEqual(primary.count("uses: ./.github/workflows/"+file+".yml"), 1)
        self.assertEqual(primary.count("uses: ./.github/workflows/ci-prepare-deps.yml"), 1)
        self.assertEqual(primary.count("shared_dependencies: true"), 5)


if __name__ == "__main__":
    unittest.main()
