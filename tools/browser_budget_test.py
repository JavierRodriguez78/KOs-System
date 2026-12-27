#!/usr/bin/env python3
"""KOs Browser's resource budgets, measured in QEMU (#173).

The kernel logs one line per document when its renderer stops
(process/web_render_channel.cpp):

    web: metrics document N: first frame F ms, renderer R KiB, browser B KiB,
         channel C KiB, cpu U ms, after first frame A of W ms, stop S ms
         (launcher L ms)

This test opens KOs Browser on the normal image with no network, visits the
built-in pages ROUNDS times (each static page stays 5 s, so the CPU it uses
once painted can be measured), runs the two pages whose scripts go past
their time and memory, then closes the browser. It checks the budgets of
kernel/docs/browser-architecture.md:

  * memory: renderer + browser + channel buffers <= 32 MiB for every document,
    the renderer within its 16 MiB private window;
  * CPU: a static page uses <= 5 % of a vCPU in the 5 s after it painted;
  * latency: <= 100 ms to cancel or close: from leaving a page whose script
    still runs, and from closing the browser, to the renderer's end. The
    same bound holds for leaving a finished page for the next one;
  * a page past its script budgets stops cleanly: the browser keeps going.

First-paint latency, and the launcher's delay before it starts the next
renderer (part of that first paint), have no budget in the ADR: they are
reported (p50, p95) with everything else in a JSON file,
$KOS_CI_EVIDENCE_DIR/browser-budget.json. KOS_QEMU_CPUS picks the vCPUs
(2 by default; the ADR asks for 1 and 4).

usage: browser_budget_test.py ISO DISK.img [--rounds N]
"""
import argparse
import json
import os
import re
import statistics
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
from browser_offline_test import (ACCENT, ERROR, MENU, MUTED, clear_address_chord, client_width, enter_address,
                                  park_browser_pointer)
from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin, run

BUDGET_TOTAL_KIB = 32 * 1024
BUDGET_RENDERER_KIB = 16 * 1024
BUDGET_IDLE_CPU = 0.05
BUDGET_STOP_P95_MS = 100
IDLE_SECONDS = 5

# Built-in pages and their titles; "static" ones are idle once painted
PAGES = [
    ("kos:/guide", "Offline guide", True),
    ("kos:/about", "About KOs Browser", True),
    ("kos:/media", "Local media", True),
    ("kos:/javascript-dom", "A page its scripts change", False),
    ("kos:/home", "Start page", True),
]

METRICS = re.compile(
    r"web: metrics document (\d+): first frame (none|\d+) ms, renderer (\d+) KiB, browser (\d+) KiB, "
    r"channel (\d+) KiB, cpu (\d+) ms, after first frame (\d+) of (\d+) ms, stop (\d+) ms \(launcher (\d+) ms\)\n")
RENDERER = re.compile(r"web: renderer 0x[0-9a-f]+ for document (\d+)")


def percentile(values, p):
    if not values:
        return None
    ordered = sorted(values)
    k = max(0, min(len(ordered) - 1, round(p / 100 * (len(ordered) + 1)) - 1))
    return ordered[k]


class Scenario:
    def __init__(self, rounds):
        self.rounds = rounds
        self.visits = []          # (document, page, static)
        self.cancels = set()      # documents left while loading or closed

    def prepare(self, _disk, work):
        self.work = Path(work)

    def qemu_args(self, _work):
        return []

    def serial(self):
        return (self.work / "serial.log").read_text(errors="replace")

    def documents(self):
        return [int(n) for n in RENDERER.findall(self.serial())]

    def exercise(self, shot, q, type_text, key):
        try:
            self._exercise(shot, q, type_text, key)
        except RuntimeError:
            evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp"))
            evidence.mkdir(parents=True, exist_ok=True)
            q("screendump", filename=str(evidence / "kos-browser-budget-failed.ppm"))
            (evidence / "kos-browser-budget-serial.log").write_text(self.serial())
            raise

    def _exercise(self, shot, q, type_text, key):
        def click(x, y):
            w, h, _ = shot()
            q("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
                {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}},
            ])
            time.sleep(0.14)
            for down in (True, False):
                q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
                time.sleep(0.14)
            park_browser_pointer(q)

        def shown(value, fg, seconds=30):
            return wait(lambda: glyph_text_origin(shot(), value, fg, 1), value, seconds)

        def visit(address, title, static):
            before = len(self.documents())
            enter_address(shot, type_text, key, address, lambda: park_browser_pointer(q),
                          focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                          clear_address=lambda: clear_address_chord(q))
            shown(title, ACCENT)
            docs = wait(lambda: (lambda d: d if len(d) > before else None)(self.documents()),
                        f"a renderer for {address}")
            self.visits.append((docs[-1], address, static))

        _, h, _ = shot()
        click(38, h - 10)
        x, y = shown("KOs Browser", MENU)
        click(x + 19, y + 3)
        shown("Start page", ACCENT)
        for r in range(self.rounds):
            for address, title, static in PAGES:
                visit(address, title, static)
                time.sleep(IDLE_SECONDS + 0.5 if static else 1)
            print(f"round {r + 1} of {self.rounds}: {len(PAGES)} pages", flush=True)
        # Past the script budgets: each stops alone, the browser goes on
        visit("kos:/javascript-loop", "A script that never ends", False)
        shown("Scripts stopped: they ran past the page's 2 seconds", ERROR)
        visit("kos:/javascript-memory", "A script that fills its memory", False)
        shown("Scripts stopped: they used up the page's memory", ERROR, 60)
        # Leaving a page whose script still runs
        visit("kos:/javascript-loop", "A script that never ends", False)
        shown("running 1 script", MUTED)
        self.cancels.add(self.visits[-1][0])
        visit("kos:/home", "Start page", True)
        shown("Ready | kos:/ page", MUTED)
        time.sleep(1)
        # Close the window: the last renderer stops with the browser
        x, y = shown("Start page", ACCENT)
        cw = client_width(shot(), x - 12, y - 68)
        click(x - 12 + cw - 11, y - 68 - 11)
        wait(lambda: not glyph_text_origin(shot(), "Start page", ACCENT, 1), "the browser closes")
        last = self.visits[-1][0]
        self.cancels.add(last)
        wait(lambda: any(int(m[0]) == last for m in METRICS.findall(self.serial())),
             "the closed browser's last document is measured")


def evaluate(scenario):
    metrics = {}
    for m in METRICS.findall(scenario.serial()):
        doc = int(m[0])
        metrics[doc] = {
            "first_frame_ms": None if m[1] == "none" else int(m[1]),
            "renderer_kib": int(m[2]), "browser_kib": int(m[3]), "channel_kib": int(m[4]),
            "cpu_ms": int(m[5]), "after_first_frame_ms": int(m[6]), "painted_for_ms": int(m[7]),
            "stop_ms": int(m[8]), "launcher_ms": int(m[9]),
        }
    failures, rows = [], []
    for doc, page, static in scenario.visits:
        m = metrics.get(doc)
        if not m:
            failures.append(f"document {doc} ({page}) was never measured")
            continue
        m.update(document=doc, page=page, static=static)
        rows.append(m)
        total = m["renderer_kib"] + m["browser_kib"] + m["channel_kib"]
        m["total_kib"] = total
        if total > BUDGET_TOTAL_KIB:
            failures.append(f"{page} (document {doc}): {total} KiB, over {BUDGET_TOTAL_KIB} KiB")
        if m["renderer_kib"] > BUDGET_RENDERER_KIB:
            failures.append(f"{page} (document {doc}): renderer {m['renderer_kib']} KiB, over its window")
        if m["first_frame_ms"] is None:
            failures.append(f"{page} (document {doc}): never painted")
        if static and m["painted_for_ms"] >= IDLE_SECONDS * 1000:
            share = m["after_first_frame_ms"] / m["painted_for_ms"]
            m["idle_cpu"] = round(share, 4)
            if share > BUDGET_IDLE_CPU:
                failures.append(f"{page} (document {doc}): {share:.1%} of a vCPU once painted, over 5 %")
    stops = [m["stop_ms"] for m in rows if m["document"] not in scenario.cancels]
    cancels = [m["stop_ms"] for m in rows if m["document"] in scenario.cancels]
    frames = [m["first_frame_ms"] for m in rows if m["first_frame_ms"] is not None]
    if len(cancels) != len(scenario.cancels):
        failures.append("a cancel or close was not measured")
    cancel_p95 = percentile(cancels, 95)
    if cancel_p95 is not None and cancel_p95 > BUDGET_STOP_P95_MS:
        failures.append(f"cancel or close: p95 {cancel_p95} ms ({cancels}), over {BUDGET_STOP_P95_MS} ms")
    stop_p95 = percentile(stops, 95)
    if stop_p95 is not None and stop_p95 > BUDGET_STOP_P95_MS:
        failures.append(f"leaving a finished page: p95 {stop_p95} ms, over {BUDGET_STOP_P95_MS} ms")
    launchers = [m["launcher_ms"] for m in rows]
    idle = [m["idle_cpu"] for m in rows if "idle_cpu" in m]
    summary = {
        "documents": len(rows),
        "first_frame_ms": {"p50": percentile(frames, 50), "p95": percentile(frames, 95), "max": max(frames, default=None)},
        "cancel_close_ms": {"samples": cancels, "p95": cancel_p95},
        "navigation_stop_ms": {"p50": percentile(stops, 50), "p95": stop_p95, "max": max(stops, default=None)},
        "launcher_ms": {"p50": percentile(launchers, 50), "p95": percentile(launchers, 95),
                        "max": max(launchers, default=None)},
        "total_kib_max": max((m["total_kib"] for m in rows), default=None),
        "renderer_kib_max": max((m["renderer_kib"] for m in rows), default=None),
        "browser_kib_max": max((m["browser_kib"] for m in rows), default=None),
        "idle_cpu_max": max(idle, default=None),
        "idle_cpu_mean": round(statistics.mean(idle), 4) if idle else None,
        "budgets": {"total_kib": BUDGET_TOTAL_KIB, "renderer_kib": BUDGET_RENDERER_KIB,
                    "idle_cpu": BUDGET_IDLE_CPU, "stop_p95_ms": BUDGET_STOP_P95_MS},
    }
    return rows, summary, failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    ap.add_argument("--rounds", type=int, default=int(os.environ.get("KOS_BUDGET_ROUNDS", "3")))
    a = ap.parse_args()
    scenario = Scenario(a.rounds)
    with tempfile.TemporaryDirectory(prefix="browser-budget-vm-") as vm:
        run(a.iso.resolve(strict=True), a.disk.resolve(strict=True), True, Path(vm), scenario=scenario)
        rows, summary, failures = evaluate(scenario)
    print(f"{'doc':>4} {'page':<22} {'paint':>6} {'rend KiB':>9} {'brow KiB':>9} {'cpu':>6} {'idle':>6} {'stop':>5} {'wait':>5}")
    for m in rows:
        idle = f"{m['idle_cpu']:.1%}" if "idle_cpu" in m else "-"
        print(f"{m['document']:>4} {m['page']:<22} {m['first_frame_ms'] or '-':>6} {m['renderer_kib']:>9} "
              f"{m['browser_kib']:>9} {m['cpu_ms']:>6} {idle:>6} {m['stop_ms']:>5} {m['launcher_ms']:>5}")
    print(json.dumps(summary, indent=2))
    evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", tempfile.gettempdir()))
    evidence.mkdir(parents=True, exist_ok=True)
    (evidence / "browser-budget.json").write_text(json.dumps({"summary": summary, "documents": rows}, indent=2))
    for f in failures:
        print(f"FAIL {f}")
    if failures:
        sys.exit(1)
    print(f"Browser budgets ({summary['documents']} documents: memory, idle CPU, cancel and close latency, "
          "script budgets stop cleanly): PASS", flush=True)


if __name__ == "__main__":
    main()
