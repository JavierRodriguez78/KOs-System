#!/usr/bin/env python3
"""Host regressions for fail-closed NET matrix evidence."""
import csv
from pathlib import Path
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import net_matrix_report as report


class MatrixReportTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.groups = list(report.GROUPS)

    def write(self, group, edits=None, name="results.tsv"):
        directory = self.root / ("network-"+group) / "kos-net-integration.ABC123"
        directory.mkdir(parents=True, exist_ok=True)
        rows = [[p, s, "pass", "0", "7"] for p, s in report.GROUPS[group]]
        if edits is not None:
            rows = edits(rows)
        (directory / "identity.tsv").write_text(f"1\t{group}\t" + "a"*40 + "\t1234\t1\n")
        path = directory / name
        with path.open("w", newline="", encoding="utf-8") as stream:
            w = csv.writer(stream, delimiter="\t")
            w.writerow(report.HEADER)
            w.writerows(rows)
        return path

    def populate(self, exclude=None):
        for group in self.groups:
            if group != exclude:
                self.write(group)

    def render(self, result="success", groups=None):
        return report.report(self.root, groups or self.groups, "a"*40, "1234", result, "1")

    def test_complete(self):
        self.populate()
        output, ok = self.render()
        self.assertTrue(ok)
        count = sum(len(stages) for stages in report.GROUPS.values())
        self.assertIn(f"{count}/{count}", output)
        self.assertIn("physical NIC, KVM", output)
        self.assertIn("## client-app", output)
        self.assertIn("## net-app", output)

    def test_missing_combined_app_test(self):
        self.populate()
        self.write("net-app", lambda r: r[:-1])
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("missing stage combined-net-app/test", output)

    def test_missing_web_app_test(self):
        self.populate()
        self.write("web-app", lambda r: r[:-1])
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("missing stage web-net-app/gui", output)

    def test_actual_workflow_matches_report(self):
        workflow = Path(__file__).resolve().parents[2] / ".github/workflows/net-integration.yml"
        self.assertEqual(set(report.workflow_groups(workflow)), set(report.GROUPS))
        self.assertEqual(report.GROUPS["net-app"],
                         (("combined-grants", "test"), ("combined-net-app", "configure"),
                          ("combined-net-app", "test")))

    def test_missing_group(self):
        self.populate(exclude="ipv4")
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("missing artifact", output)
        self.assertIn("| ipv4 | FAIL / MISSING", output)

    def test_missing_test_stage(self):
        self.populate()
        self.write("driver", lambda r: r[:-1])
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("missing stage recovery/test", output)

    def test_failed_stage(self):
        self.populate()
        def bad(r):
            r[1][2:4] = ["fail", "124"]
            return r
        self.write("driver", bad)
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("failed tx/test (exit 124)", output)

    def test_inconsistent_exit(self):
        self.populate()
        def bad(r):
            r[0][3] = "2"
            return r
        self.write("driver", bad)
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("inconsistent exit status", output)

    def test_duplicate_row(self):
        self.populate()
        self.write("driver", lambda r: r + r[:1])
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("duplicate stage tx/configure", output)

    def test_unknown_row_no_injection(self):
        self.populate()
        needle = "<script|evil>"
        self.write("driver", lambda r: r + [[needle, "test", "pass", "0", "1"]])
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertNotIn(needle, output)
        self.assertIn("unexpected profile/stage", output)

    def test_bad_numeric(self):
        self.populate()
        def bad(r):
            r[0][4] = "-1"
            return r
        self.write("driver", bad)
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("invalid numeric data", output)

    def test_two_results_files(self):
        self.populate()
        extra = self.root/"network-driver"/"another"/"results.tsv"
        extra.parent.mkdir()
        extra.write_text("garbage")
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("expected exactly one regular results.tsv", output)

    def test_job_failure_even_with_all_green_rows(self):
        self.populate()
        for result in ("failure", "cancelled", "skipped"):
            output, ok = self.render(result)
            self.assertFalse(ok)
            self.assertIn(f"conclusion: `{result}`", output)

    def test_historical_group_subset(self):
        for group in self.groups:
            if group not in ("client-app", "net-app", "web-app"):
                self.write(group)
        _, ok = self.render(groups=[x for x in self.groups if x not in ("client-app", "net-app", "web-app")])
        self.assertTrue(ok)

    def test_workflow_matrix(self):
        path = self.root / "workflow.yml"
        path.write_text("strategy:\n  matrix:\n    suite: [driver, client-app, ipv4]\n")
        self.assertEqual(report.workflow_groups(path), ["driver", "client-app", "ipv4"])
        for bad in ("suite: [driver, unknown]\n", "suite: [driver, driver]\n",
                    "suite:\n  - driver\n", "suite: [driver]\nsuite: [ipv4]\n"):
            path.write_text(bad)
            with self.assertRaises(ValueError):
                report.workflow_groups(path)

    def test_same_revision_previous_attempt_allowed(self):
        self.populate()
        output, ok = report.report(self.root, self.groups, "a"*40, "1234", "success", "2", require_identity=True)
        self.assertTrue(ok)
        self.assertIn("59/59", output)

    def test_mismatched_identity_blocks(self):
        self.populate()
        p = self.write("driver").with_name("identity.tsv")
        for identity in ("", "1\tdriver\t" + "b"*40 + "\t1234\t1\n",
                         "1\tdriver\t" + "a"*40 + "\t9999\t1\n",
                         "1\tdriver\t" + "a"*40 + "\t1234\t2\n"):
            p.write_text(identity)
            output, ok = report.report(self.root, self.groups, "a"*40, "1234", "success", "1", require_identity=True)
            self.assertFalse(ok)
            self.assertIn("missing or mismatched revision/run identity", output)

    def test_matrix_selection_incomplete_blocks(self):
        self.populate()
        output, ok = report.report(self.root, self.groups, "a"*40, "1234", "success", "1", require_identity=True, matrix_valid=False)
        self.assertFalse(ok)
        self.assertIn("workflow suite list omits", output)

    def test_bad_header(self):
        self.populate()
        path = self.write("driver")
        path.write_text("profile\tstage\n")
        output, ok = self.render()
        self.assertFalse(ok)
        self.assertIn("invalid results.tsv header", output)


if __name__ == "__main__":
    unittest.main()
