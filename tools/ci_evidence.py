#!/usr/bin/env python3
"""CI phase supervisor: bounded process groups, live output, partial evidence."""
import argparse
import json
import os
from pathlib import Path
import re
import selectors
import signal
import subprocess
import sys
import time
import uuid

PHASES = {"configure", "build", "build_test", "test", "boot", "dependencies", "external_download", "evidence"}
OUTCOMES = {"pass", "phase_timeout", "job_budget_exhausted", "interrupted", "orphaned_process",
            "apt_infrastructure", "dependency_install_failure", "dependency_failure",
            "configure_failure", "build_failure", "test_timeout", "assertion_failure",
            "test_failure", "mixed_failure", "external_download_failure", "execution_failure"}
IDENTIFIER = re.compile(r"[A-Za-z0-9_.-]{1,80}\Z")
LOG_LIMIT = 8 * 1024**2
TAIL_LIMIT = 128 * 1024
GRACE = 3.0
HEARTBEAT = 60.0


def duration(value):
    m = re.fullmatch(r"(\d+(?:\.\d+)?)([sm]?)", value)
    if not m:
        raise ValueError("invalid phase timeout")
    n = float(m[1]) * (60 if m[2] == "m" else 1)
    if not 0 < n <= 7200:
        raise ValueError("phase timeout outside bounds")
    return n


def classify(phase, rc, tail, stopped=None):
    if stopped:
        return stopped
    if rc == 0:
        return "pass"
    text = tail.decode("utf-8", errors="replace")
    if phase == "dependencies":
        if "KOS_APT_FAILURE phase=infrastructure dependency_download_exhausted" in text:
            return "apt_infrastructure"
        if "KOS_APT_FAILURE phase=install dpkg_or_apt" in text:
            return "dependency_install_failure"
        return "dependency_failure"
    if phase == "external_download":
        return "external_download_failure"
    if phase == "configure":
        return "configure_failure"
    if phase == "build" or (phase == "build_test" and re.search(
            r"(?m)^(?:[^\n]*:\d+:\d+: (?:fatal )?error:|[^\n]*fatal error:|collect2: error:|[^\n]*undefined reference to )", text)):
        return "build_failure"
    if phase in ("test", "build_test", "boot"):
        # Require explicit exception/assertion diagnostics, not the mere word
        # timeout in a successfully handled network test or a test description.
        if re.search(r"(?mi)^(?:[\w.]*TimeoutExpired:|TimeoutError:|RuntimeError: (?:timed out:|timeout waiting for ))", text):
            return "test_timeout"
        if re.search(r"(?mi)^(?:AssertionError(?::|$)|[^\n]*Assertion [^\n]* failed\.)", text):
            return "assertion_failure"
        return "mixed_failure" if phase == "build_test" else "test_failure"
    return "execution_failure"


class Evidence:
    def __init__(self, directory, phase, label, limit):
        self.start = time.monotonic()
        self.phase, self.label = phase, label
        self.limit = limit
        self.dir = Path(directory) if directory else None
        self.log = None
        self.written = self.total = 0
        self.tail = bytearray()
        self.path = None
        if self.dir:
            self.dir.mkdir(parents=True, exist_ok=True)
            stem = f"{phase}-{label}-{uuid.uuid4().hex[:12]}"
            self.path = self.dir / (stem + ".json")
            self.log = (self.dir / (stem + ".log")).open("xb")
        self.update("running")

    def update(self, status, rc=None, outcome=None):
        data = {"phase": self.phase, "label": self.label, "status": status,
                "limit_seconds": self.limit, "elapsed_ms": round((time.monotonic()-self.start)*1000),
                "output_bytes": self.total, "rc": rc, "outcome": outcome,
                "log_truncated": self.total > LOG_LIMIT}
        if self.path:
            tmp = self.path.with_suffix(".tmp")
            tmp.write_text(json.dumps(data, sort_keys=True) + "\n")
            tmp.replace(self.path)

    def append(self, chunk):
        self.total += len(chunk)
        self.tail.extend(chunk)
        if len(self.tail) > TAIL_LIMIT:
            del self.tail[:-TAIL_LIMIT]
        if self.log and self.written < LOG_LIMIT:
            out = chunk[:LOG_LIMIT-self.written]
            self.log.write(out)
            self.log.flush()
            self.written += len(out)
        try:
            sys.stdout.buffer.write(chunk)
            sys.stdout.buffer.flush()
        except BrokenPipeError:
            # Evidence is still retained if a log consumer disappeared.
            pass

    def close(self, rc, outcome):
        if self.log:
            if self.total > LOG_LIMIT:
                self.log.write(b"\n[CI log truncated; final tail follows]\n")
                self.log.write(self.tail)
            self.log.close()
        self.update("completed", rc, outcome)
        if self.tail and self.tail[-1] != 10:
            print(flush=True)
        print(f"KOS_CI_RESULT {self.phase} {self.label} outcome={outcome} rc={rc}", flush=True)


def job_remaining():
    raw = os.environ.get("KOS_CI_JOB_DEADLINE")
    if not raw:
        return None
    if not re.fullmatch(r"\d{1,12}", raw):
        raise ValueError("invalid job evidence deadline")
    return max(0.0, int(raw) - time.time())


def supervise(phase, label, command, limit=None, evidence_dir=None):
    # APT owns its download deadlines and must not be killed halfway through
    # dpkg by an inner timer. Runner's hard step/job cap remains a last resort.
    remaining = None if phase == "dependencies" else job_remaining()
    job_bound = remaining is not None and (limit is None or remaining <= limit)
    if job_bound:
        limit = remaining
    ev = Evidence(evidence_dir, phase, label, limit)
    if limit is not None and limit <= 0:
        ev.close(124, "job_budget_exhausted")
        return 124
    started = time.monotonic()
    stop_at = started + limit if limit is not None else float("inf")
    next_beat = started + HEARTBEAT
    interrupted = []
    previous = {}
    proc = None
    selector = selectors.DefaultSelector()
    stopped, stop_deadline, exited_at = None, None, None

    def handle(signum, frame):
        if not interrupted:
            interrupted.append(signum)

    def group_signal(sig):
        # Only the process group we just created; never signal unrelated VMs.
        try:
            os.killpg(proc.pid, sig)
        except ProcessLookupError:
            pass

    def stop(reason):
        nonlocal stopped, stop_deadline
        if stopped is None:
            stopped = reason
            stop_deadline = time.monotonic() + GRACE
            group_signal(signal.SIGTERM)

    try:
        for sig in (signal.SIGINT, signal.SIGTERM):
            previous[sig] = signal.signal(sig, handle)
        try:
            proc = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    start_new_session=True,
                                    env=dict(os.environ, PYTHONUNBUFFERED="1"))
        except FileNotFoundError:
            ev.close(127, "execution_failure")
            return 127
        except PermissionError:
            ev.close(126, "execution_failure")
            return 126
        selector.register(proc.stdout, selectors.EVENT_READ)
        while True:
            now = time.monotonic()
            if interrupted:
                stop("interrupted")
            elif now >= stop_at:
                stop("job_budget_exhausted" if job_bound else "phase_timeout")
            if proc.poll() is not None:
                if exited_at is None:
                    exited_at = now
                if selector.get_map() and now-exited_at > GRACE:
                    stop("orphaned_process")
                if not selector.get_map():
                    # A signalled descendant may have closed stdout but still
                    # be alive; the bounded group will be killed before return.
                    if stopped:
                        group_signal(signal.SIGKILL)
                    break
            if stopped and now >= stop_deadline:
                group_signal(signal.SIGKILL)
                # A child which escaped the group cannot hold CI forever.
                if proc.poll() is not None and now-stop_deadline > 1:
                    break
            if now >= next_beat:
                print(f"KOS_CI_PROGRESS {phase} {label} elapsed_s={int(now-started)}", flush=True)
                ev.update("running")
                next_beat = now + HEARTBEAT
            for key, _ in selector.select(0.1):
                chunk = os.read(key.fileobj.fileno(), 65536)
                if chunk:
                    ev.append(chunk)
                else:
                    selector.unregister(key.fileobj)
        rc = proc.wait(timeout=GRACE)
        if stopped in ("phase_timeout", "job_budget_exhausted"):
            rc = 124
        elif stopped == "interrupted":
            rc = 128 + interrupted[0]
        elif stopped == "orphaned_process" and rc == 0:
            rc = 1
        elif rc < 0:
            rc = 128 - rc
        ev.close(rc, classify(phase, rc, ev.tail, stopped))
        return rc
    finally:
        if proc is not None:
            if proc.poll() is None:
                group_signal(signal.SIGKILL)
                proc.wait(timeout=GRACE)
            proc.stdout.close()
        selector.close()
        for sig, old in previous.items():
            signal.signal(sig, old)


def summarize(directory):
    lines = ["## CI phase evidence", "", "| Phase | Label | State | Cause | Exit | Time (s) |",
             "|---|---|---|---|---:|---:|"]
    count = 0
    for p in sorted(Path(directory).glob("*.json"))[:1024]:
        try:
            if p.is_symlink() or p.stat().st_size > 8192:
                continue
            r = json.loads(p.read_text())
            if r["phase"] not in PHASES or not IDENTIFIER.fullmatch(r["label"]):
                continue
            if r["status"] not in ("running", "completed") or r["outcome"] not in OUTCOMES | {None}:
                continue
            rc, ms = r["rc"], r["elapsed_ms"]
            if rc is not None and (type(rc) is not int or not 0 <= rc <= 255):
                continue
            if type(ms) is not int or not 0 <= ms <= 86400000:
                continue
            if (r["status"] == "running" and (rc is not None or r["outcome"] is not None)
                    or r["status"] == "completed" and (rc is None or r["outcome"] is None
                        or (rc == 0) != (r["outcome"] == "pass"))):
                continue
            lines.append(f"| {r['phase']} | {r['label']} | {r['status']} | {r['outcome'] or 'incomplete'} | {rc if rc is not None else '-'} | {ms/1000:.1f} |")
            count += 1
        except (OSError, ValueError, TypeError, KeyError):
            continue
    if not count:
        lines.extend(["", "No phase records; tests may not have started."])
    lines.extend(["", "A running or missing phase is not a pass. Job conclusion and matrix evidence remain authoritative."])
    return "\n".join(lines)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("directory")
    args = p.parse_args()
    print(summarize(args.directory))
