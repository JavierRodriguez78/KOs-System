#!/usr/bin/env python3
"""Aggregate the offline NET matrix artifacts without silently accepting missing stages."""
import argparse
import csv
from dataclasses import dataclass
from pathlib import Path
import re
import sys


def pair(*profiles):
    return tuple((profile, stage) for profile in profiles for stage in ("configure", "test"))


GROUPS = {
    "driver": pair("tx", "rx", "recovery"),
    "transport": pair("client", "client-memory", "server"),
    "ring3": (("user-grants", "test"),) + pair("user-tcp", "user-outgoing-ss", "user-dns"),
    "ring3-memory": pair("mailbox-memory", "passive-local-memory"),
    "dns-seeded": pair("dns-wire", "user-dns-seeded"),
    "dns-app": pair("user-dns-app"),
    "local-app": (("local-grants", "test"),) + pair("tcp-local-app"),
    "e1000-app": pair("tcp-e1000-app"),
    "client-app": pair("client-policy", "tcp-client-app"),
    "net-app": (("combined-grants", "test"),) + pair("combined-net-app"),
    "web-app": (("web-egress-policy", "test"),) + pair("web-net-app") + (("web-net-app", "gui"),),
    "passive": pair("passive-mailbox", "passive-ring3", "passive-loopback",
                    "passive-local-pair", "passive-incoming-ss"),
    "ipv4": pair("ipv4-1vcpu", "ipv4-4vcpu"),
}
HEADER = ["profile", "stage", "status", "exit_code", "elapsed_seconds"]
MAX_TSV_BYTES = 64 * 1024
MAX_ROWS = 128


@dataclass(frozen=True)
class Stage:
    status: str
    exit_code: int
    seconds: int


def inspect(group, root, identity=None):
    """Return checked rows and deterministic problems; unknown data is never displayed."""
    expected = set(GROUPS[group])
    directory = root / ("network-" + group)
    rows, problems = {}, []
    if not directory.is_dir():
        return rows, ["missing artifact"]
    candidates = sorted(directory.rglob("results.tsv"))
    if len(candidates) != 1 or candidates[0].is_symlink():
        return rows, ["expected exactly one regular results.tsv"]
    path = candidates[0]
    if identity is not None:
        revision, run_id, attempt = identity
        meta = path.with_name("identity.tsv")
        try:
            if meta.is_symlink() or not meta.is_file() or meta.stat().st_size > 512:
                raise ValueError()
            fields = meta.read_text(encoding="ascii").strip().split("\t")
            if (len(fields) != 5 or fields[:4] != ["1", group, revision, run_id]
                    or not re.fullmatch(r"[1-9][0-9]{0,6}", fields[4])
                    or int(fields[4]) > int(attempt)):
                raise ValueError()
        except (OSError, UnicodeError, ValueError):
            return rows, ["missing or mismatched revision/run identity"]
    try:
        if path.stat().st_size > MAX_TSV_BYTES or not path.is_file():
            return rows, ["invalid results.tsv size or type"]
        with path.open(encoding="utf-8", newline="") as stream:
            reader = csv.reader(stream, delimiter="\t", strict=True)
            if next(reader, None) != HEADER:
                return rows, ["invalid results.tsv header"]
            for number, row in enumerate(reader, 2):
                if number > MAX_ROWS + 1:
                    problems.append("too many result rows")
                    break
                if len(row) != 5:
                    problems.append(f"malformed row {number}")
                    continue
                profile, stage, status, code_text, elapsed_text = row
                key = (profile, stage)
                if key not in expected:
                    problems.append(f"unexpected profile/stage at row {number}")
                    continue
                if key in rows:
                    problems.append(f"duplicate stage {profile}/{stage}")
                    continue
                if not re.fullmatch(r"[0-9]{1,3}", code_text) or not re.fullmatch(r"[0-9]{1,7}", elapsed_text):
                    problems.append(f"invalid numeric data at {profile}/{stage}")
                    continue
                code, elapsed = int(code_text), int(elapsed_text)
                if code > 255 or status not in {"pass", "fail"} or (status == "pass") != (code == 0):
                    problems.append(f"inconsistent exit status at {profile}/{stage}")
                    continue
                rows[key] = Stage(status, code, elapsed)
    except (OSError, UnicodeError, csv.Error):
        problems.append("unreadable or invalid results.tsv")
    for profile, stage in GROUPS[group]:
        data = rows.get((profile, stage))
        if data is None:
            problems.append(f"missing stage {profile}/{stage}")
        elif data.status == "fail":
            problems.append(f"failed {profile}/{stage} (exit {data.exit_code})")
    return rows, problems


def report(root, groups, revision, run_id, job_result, attempt, require_identity=False, matrix_valid=True):
    details = []
    total, passed = 0, 0
    for group in groups:
        rows, problems = inspect(group, root, (revision, run_id, attempt) if require_identity else None)
        expected = len(GROUPS[group])
        successful = sum(r.status == "pass" for r in rows.values())
        total += expected
        passed += successful
        details.append((group, rows, problems, expected, successful))
    ok = matrix_valid and job_result == "success" and all(not row[2] for row in details)
    lines = [
        "# NET integration evidence (#237)", "",
        f"**Result: {'PASS' if ok else 'INCOMPLETE / FAIL'}**", "",
        f"- Tested checkout revision: `{revision}`",
        f"- GitHub Actions run {run_id}, attempt {attempt}; matrix job conclusion: `{job_result}`",
        "- Scope: offline reference QEMU TCG, suites exercising 1 and 4 vCPU as defined by each test.",
        "- No claim of physical NIC, KVM, arbitrary Internet, IPv6 or production TLS support.",
        f"- Successful required stages: {passed}/{total}. A stage is not a CPU-specific test count.",
        "", "| Suite | Evidence | Passed stages | Runner time (s) |",
        "|---|---|---:|---:|",
    ]
    if not matrix_valid:
        lines[3:3] = ["The workflow suite list omits required NET stages.", ""]
    for group, rows, problems, expected, successful in details:
        elapsed = sum(row.seconds for row in rows.values())
        lines.append(f"| {group} | {'PASS' if not problems else 'FAIL / MISSING'} | {successful}/{expected} | {elapsed} |")
    for group, rows, problems, _, _ in details:
        lines.extend(["", f"## {group}", "", "| Profile | Stage | Status | Exit | Time (s) |",
                      "|---|---|---|---:|---:|"])
        for profile, stage in GROUPS[group]:
            r = rows.get((profile, stage))
            lines.append(f"| {profile} | {stage} | {r.status} | {r.exit_code} | {r.seconds} |"
                         if r else f"| {profile} | {stage} | missing | - | - |")
        if problems:
            lines.extend(["", *("- " + problem for problem in problems)])
    lines.extend(["", "This report proves only the selected profiles and their recorded stages.",
                  "Review #164, #236 and #237 separately before changing the roadmap's completion status.", ""])
    return "\n".join(lines), ok


def workflow_groups(path):
    # The existing repository workflow uses an inline suite sequence. Fail
    # closed on a schema/layout change instead of silently omitting a suite.
    # This avoids a second unchecked copy of the matrix group list.
    matches = re.findall(r"^\s*suite:\s*\[([^\]\n]+)\]\s*$", path.read_text(encoding="utf-8"), re.MULTILINE)
    if len(matches) != 1:
        raise ValueError("expected exactly one inline workflow matrix suite list")
    groups = [part.strip() for part in matches[0].split(",")]
    if not groups or len(groups) != len(set(groups)) or any(group not in GROUPS for group in groups):
        raise ValueError("unknown or duplicate workflow matrix suite")
    return groups


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--artifact-root", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--revision", required=True)
    parser.add_argument("--run-id", required=True)
    parser.add_argument("--attempt", required=True)
    parser.add_argument("--job-result", choices=("success", "failure", "cancelled", "skipped"), required=True)
    selection = parser.add_mutually_exclusive_group()
    selection.add_argument("--groups", nargs="+", choices=tuple(GROUPS))
    selection.add_argument("--workflow", type=Path, help="read the current inline CI suite list")
    args = parser.parse_args()
    if not re.fullmatch(r"[0-9a-f]{40}", args.revision):
        parser.error("revision must be the full tested Git SHA")
    if not args.run_id.isascii() or not args.run_id.isdecimal() or not args.attempt.isascii() or not args.attempt.isdecimal():
        parser.error("run-id and attempt must be positive ASCII integers")
    try:
        groups = workflow_groups(args.workflow) if args.workflow else (args.groups or list(GROUPS))
    except (OSError, UnicodeError, ValueError) as err:
        parser.error(str(err))
    if int(args.run_id) < 1 or int(args.attempt) < 1 or len(groups) != len(set(groups)):
        parser.error("invalid run metadata or duplicate groups")
    matrix_valid = not args.workflow or set(groups) == set(GROUPS)
    if args.workflow and not matrix_valid:
        groups = list(GROUPS)
    markdown, ok = report(args.artifact_root, groups, args.revision, args.run_id,
                          args.job_result, args.attempt, require_identity=bool(args.workflow), matrix_valid=matrix_valid)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(markdown, encoding="utf-8")
    print(markdown)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
