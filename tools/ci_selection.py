#!/usr/bin/env python3
"""Conservative CI plan. Only verified documentation-only PR merge trees are light."""
import argparse
import json
import os
import re
import subprocess
import sys
import time

SUITES = ("ring3", "net", "lan", "http", "tls", "renderer", "x86_64")
JOBS = ("prepare-dependencies", "prepare-images", "shards",
        "net", "lan", "http", "tls", "renderer", "x86_64")
SHA = re.compile(r"[0-9a-f]{40}")
DOC = re.compile(r"(?:Readme\.md|(?:docs|kernel/docs)/[A-Za-z0-9][A-Za-z0-9_.-]*\.md)")
REGULAR = b"100644"
MAX_FILES = 500
MAX_DOC = 2 * 1024 * 1024
MAX_TOTAL_DOC = 8 * 1024 * 1024
CLASSIFY_SECONDS = 30


def git(*args):
    return subprocess.check_output(["git", *args], stderr=subprocess.DEVNULL, timeout=30)


def classify(event, revision, base, head, *, base_ref="main", command=git):
    """Return mode and reason. A missing, ambiguous or non-doc diff always runs full."""
    if event != "pull_request" or base_ref != "main":
        return "full", "not a PR merge into main"
    if not all(SHA.fullmatch(x or "") for x in (revision, base, head)):
        return "full", "missing or invalid revision"
    try:
        deadline = time.monotonic() + CLASSIFY_SECONDS
        if command("rev-parse", "HEAD").decode().strip() != revision:
            return "full", "checkout mismatch"
        parents = command("rev-list", "--parents", "-n", "1", revision).decode().split()
        if parents != [revision, base, head]:
            return "full", "unverified merge parents"
        raw = command("diff", "--raw", "--no-abbrev", "--no-renames", "--no-ext-diff",
                      "--no-textconv", "-z", base, revision, "--")
        if not raw or not raw.endswith(b"\0"):
            return "full", "empty or incomplete diff"
        rows = raw[:-1].split(b"\0")
        if len(rows) % 2 or not 1 <= len(rows) // 2 <= MAX_FILES:
            return "full", "invalid or too large diff"
        seen = set()
        total_size = 0
        for meta, name in zip(rows[::2], rows[1::2]):
            if time.monotonic() > deadline:
                return "full", "classification budget exceeded"
            path = name.decode("ascii")
            if path in seen or not DOC.fullmatch(path):
                return "full", "non-doc or unknown path"
            seen.add(path)
            fields = meta.split()
            if len(fields) != 5:
                return "full", "invalid diff record"
            before, after, old_oid, new_oid, status = fields
            if (after != REGULAR or status not in (b"A", b"M") or
                    before != (b":100644" if status == b"M" else b":000000") or
                    not SHA.fullmatch(old_oid.decode()) or not SHA.fullmatch(new_oid.decode()) or
                    new_oid == b"0" * 40 or
                    (old_oid == b"0" * 40) != (status == b"A") or old_oid == new_oid):
                return "full", "deletion, move, mode or non-regular file"
            oid = new_oid.decode()
            size = int(command("cat-file", "-s", oid))
            if not 0 <= size <= MAX_DOC:
                return "full", "document size outside bounds"
            total_size += size
            if total_size > MAX_TOTAL_DOC:
                return "full", "document payload budget exceeded"
            data = command("cat-file", "blob", oid)
            if len(data) != size or b"\0" in data:
                return "full", "invalid document payload"
            data.decode("utf-8")
        if time.monotonic() > deadline:
            return "full", "classification budget exceeded"
        return "docs", f"{len(seen)} verified UTF-8 Markdown files"
    except (OSError, ValueError, UnicodeError, subprocess.SubprocessError):
        return "full", "diff or document verification unavailable"


def require_coverage(mode, results, reuse):
    """Validate all job outcomes; a skipped suite is only valid for a verified docs plan."""
    if not isinstance(results, dict) or set(results) != {"selection", *JOBS}:
        raise ValueError("missing or unexpected job results")
    if mode not in ("docs", "full") or results["selection"] != "success":
        raise ValueError("missing selection evidence")
    expected = {key: ("skipped" if mode == "docs" else "success") for key in JOBS}
    if not reuse:
        expected["prepare-images"] = "skipped"
    for job, outcome in expected.items():
        if results[job] != outcome:
            raise ValueError(f"{job}: expected {outcome}, got {results[job]}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("classify", "gate"))
    args = parser.parse_args()
    if args.command == "classify":
        mode, reason = classify(os.environ.get("GITHUB_EVENT_NAME"), os.environ.get("GITHUB_SHA"),
                                os.environ.get("PR_BASE"), os.environ.get("PR_HEAD"),
                                base_ref=os.environ.get("PR_BASE_REF"))
        print(reason, file=sys.stderr)
        print(mode)
        return 0
    try:
        needs = json.loads(os.environ["CI_NEEDS"])
        results = {job: data["result"] for job, data in needs.items()}
        mode = needs["selection"]["outputs"]["mode"]
        require_coverage(mode, results, os.environ.get("KOS_CI_REUSE_IMAGES", "1") != "0")
        if mode == "docs":
            verified, reason = classify(os.environ.get("GITHUB_EVENT_NAME"), os.environ.get("GITHUB_SHA"),
                                        os.environ.get("PR_BASE"), os.environ.get("PR_HEAD"),
                                base_ref=os.environ.get("PR_BASE_REF"))
            if verified != "docs":
                raise ValueError("documentation evidence no longer valid")
            print("Documentation-only: " + reason + "; all runtime suites not applicable.")
        else:
            print("All seven runtime suites succeeded; validating Ring 3 receipts and the architecture matrix next.")
    except (KeyError, TypeError, ValueError) as error:
        print(f"CI coverage rejected: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
