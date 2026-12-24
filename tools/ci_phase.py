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
    if len(sys.argv) < 5 or sys.argv[3] != "--":
        print("usage: ci_phase.py PHASE LABEL -- COMMAND [ARG...]", file=sys.stderr)
        return 2
    phase, label = sys.argv[1:3]
    start = begin(phase, label)
    try:
        rc = subprocess.call(sys.argv[4:])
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
