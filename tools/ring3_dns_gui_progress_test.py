#!/usr/bin/env python3
"""Prove a second graphical terminal responds while local DNS is delayed."""
import os
from pathlib import Path
import sys
import tempfile
from threading import Event
import time

from context_menu_test import wait
from ring3_trace_fixture import trace_fixture
from shell_scrollback_test import glyph_text_origin, run

ACCENT = bytes.fromhex("5eead4")
ROUTE_A = b"\x05route\x04test\x00\x00\x01\x00\x01"
SLOW_A = b"\x04slow\x04test\x00\x00\x01\x00\x01"


class Scenario:
    def __init__(self, cpus):
        self.cpus = cpus
        self.request = Event()
        self.release = Event()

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
        def tab_origin():
            w, _, rgb = shot()
            offset = rgb.find(ACCENT * 115)
            return (offset // 3 % w, offset // 3 // w) if offset >= 0 else None

        def click(x, y):
            w, h, _ = shot()
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
                {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}}])
            time.sleep(0.15)
            for down in (True, False):
                qmp("input-send-event", events=[
                    {"type": "btn", "data": {"button": "left", "down": down}}])
                time.sleep(0.18)
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": 0}},
                {"type": "abs", "data": {"axis": "y", "value": 0}}])

        def command(text):
            type_text(text)
            key("ret")

        def shown(text):
            return glyph_text_origin(shot(), text)

        x, y = wait(tab_origin, "first terminal tab")
        command("runuser probe-dns-gui")
        if not self.request.wait(5):
            raise RuntimeError("The first tab did not send its DNS A query")
        start = time.monotonic()
        click(x + 126, y - 10)
        wait(lambda: tab_origin() == (x + 116, y), "second tab selected", 3)
        if shown("memory (KiB):"):
            raise RuntimeError("Unexpected output before issuing the second-tab command")
        command("free")
        wait(lambda: shown("memory (KiB):"), "new Ring 3 output drawn in second tab", 4)
        self.release.set()
        elapsed_ms = round((time.monotonic() - start) * 1000)
        click(x + 15, y - 10)
        wait(lambda: tab_origin() == (x, y), "first tab selected again", 3)
        wait(lambda: shown("GUI wait PASS") and shown("exit 0"),
             "first tab resolved the delayed query, cancelled the next query and exited", 8)
        print(f"DNS GUI progress: PASS ({self.cpus} vCPU, "
              f"second-tab output visible before response in {elapsed_ms} ms)", flush=True)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        scenario = Scenario(cpus)
        queries = []
        with tempfile.TemporaryDirectory(prefix="kos-dns-gui-") as directory, \
                trace_fixture(dns_queries=queries, dns_reply_gate=scenario.gate) as (fd, _):
            try:
                run(iso, seed, True, Path(directory), trace_fd=fd, scenario=scenario)
            finally:
                scenario.release.set()
        if ROUTE_A not in queries or SLOW_A not in queries:
            raise RuntimeError("Expected the delayed route query and the cancelled slow query")
