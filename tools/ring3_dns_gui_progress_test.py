#!/usr/bin/env python3
"""Prove a second graphical terminal responds while local DNS is delayed."""
import os
from pathlib import Path
import sys
import tempfile
from threading import Event
import time

from ring3_trace_fixture import trace_fixture
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import run

ROUTE_A = b"\x05route\x04test\x00\x00\x01\x00\x01"
SLOW_A = b"\x04slow\x04test\x00\x00\x01\x00\x01"


class Scenario:
    def __init__(self, cpus):
        self.cpus = cpus
        self.request = Event()
        self.release = Event()
        self.completed = Event()

    def gate(self, question):
        if question != ROUTE_A:
            return True
        self.request.set()
        return self.release.wait(timeout=12)

    def prepare(self, _disk, _temp):
        pass  # The private e1000 fixture installs a static route and resolver.

    def qemu_args(self, _temp):
        return []

    def exercise(self, shot, qmp, type_text, key):
        tabs = ProgressTabs(shot, qmp, type_text, key)
        tabs.prepare_second()
        tabs.command("runuser probe-dns-gui")
        if not self.request.wait(5):
            raise RuntimeError("The first tab did not send its DNS A query")
        start = time.monotonic()
        tabs.fresh_second_result()
        self.release.set()
        elapsed_ms = round((time.monotonic() - start) * 1000)
        tabs.wait_first_result("first tab resolved the delayed query, cancelled the next query and exited")
        self.completed.set()
        print(f"DNS GUI progress: PASS ({self.cpus} vCPU, "
              f"second-tab output visible before response in {elapsed_ms} ms)", flush=True)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        scenario = Scenario(cpus)
        queries = []
        with tempfile.TemporaryDirectory(prefix="kos-dns-gui-") as directory, \
                trace_fixture(dns_queries=queries, dns_reply_gate=scenario.gate,
                              guest_completed=scenario.completed) as (fd, _):
            try:
                run(iso, seed, True, Path(directory), trace_fd=fd, scenario=scenario)
            finally:
                scenario.release.set()
        if ROUTE_A not in queries or SLOW_A not in queries:
            raise RuntimeError("Expected the delayed route query and the cancelled slow query")
