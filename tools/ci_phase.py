#!/usr/bin/env python3
"""Measure a CI phase without logging command arguments or changing its exit status."""
import functools
import os
import re
import subprocess
import sys
import time

PHASES = {"configure", "build", "build_test", "test", "boot", "dependencies",
          "external_download", "evidence"}


def enabled():
    return os.environ.get("GITHUB_ACTIONS") == "true" or os.environ.get("KOS_CI_METRICS") == "1"


def begin(phase, label):
    if phase not in PHASES or not re.fullmatch(r"[a-zA-Z0-9_.-]{1,80}", label):
        raise ValueError("invalid CI metric identifier")
    if enabled():
        print(f"KOS_CI_METRIC {phase} {label} start", flush=True)
    return time.monotonic_ns()


def end(phase, label, start, rc=0):
    if enabled():
        elapsed_ms = (time.monotonic_ns() - start) // 1_000_000
        print(f"KOS_CI_METRIC {phase} {label} end elapsed_ms={elapsed_ms} rc={rc}", flush=True)


def measured(phase, label):
    """Emit nested timings, preserving exceptions and return values."""
    def decorate(func):
        @functools.wraps(func)
        def run(*args, **kwargs):
            start = begin(phase, label)
            try:
                result = func(*args, **kwargs)
            except BaseException:
                end(phase, label, start, 1)
                raise
            end(phase, label, start)
            return result
        return run
    return decorate


def main():
    if len(sys.argv) < 5:
        print("usage: ci_phase.py PHASE LABEL [--limit 8m] -- COMMAND [ARG...]", file=sys.stderr)
        return 2
    phase, label = sys.argv[1:3]
    limit = None
    offset = 3
    if sys.argv[offset] == "--limit":
        from ci_evidence import duration
        try:
            limit = duration(sys.argv[offset + 1])
        except (IndexError, ValueError):
            return 2
        offset += 2
    if len(sys.argv) <= offset + 1 or sys.argv[offset] != "--":
        return 2
    start = begin(phase, label)
    command = sys.argv[offset+1:]
    evidence = os.environ.get("KOS_CI_EVIDENCE_DIR")
    if limit is not None or evidence or os.environ.get("KOS_CI_JOB_DEADLINE"):
        from ci_evidence import supervise
        rc = supervise(phase, label, command, limit, evidence)
    else:
        # Keep legacy direct wrapper behavior when no supervision is requested.
        try:
            rc = subprocess.call(command)
        except FileNotFoundError:
            rc = 127
        except PermissionError:
            rc = 126
        if rc < 0:
            rc = 128 - rc
    end(phase, label, start, rc)
    return rc


if __name__ == "__main__":
    sys.exit(main())
