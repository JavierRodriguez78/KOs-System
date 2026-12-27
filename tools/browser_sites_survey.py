#!/usr/bin/env python3
"""Open public web sites in KOs Browser and record what it shows (#174).

Boots the normal image with entropy=rdseed-vm and QEMU's user network, opens
KOs Browser from the desktop and, for each address, types it, waits for the
status line to settle, reads it and the page's title off the framebuffer
(the 8x8 font, exact pixels) and saves a screenshot. The result is a JSON
file and a Markdown table for kernel/docs/browser-mvp.md.

Needs Internet access, and depends on sites that change: a survey, not a
test. It exits 0 whatever the sites answer, and 1 only if the browser
stopped answering.

usage: browser_sites_survey.py ISO DISK.img [--out DIR] [ADDRESS ...]
"""
from pathlib import Path
import argparse
import json
import os
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
import browser_offline_test
from browser_offline_test import (ACCENT, ERROR, MENU, MUTED, clear_address_chord, enter_address,
                                  park_browser_pointer)
from context_menu_test import pixel, wait
from shell_scrollback_test import GLYPHS, glyph_text_origin, run

# Short enough for the address field the input check reads (< 35 characters)
SITES = (
    "www.example.org",
    "info.cern.ch",
    "www.gnu.org",
    "text.npr.org",
    "lite.cnn.com",
    "www.kernel.org",
    "www.debian.org",
    "news.ycombinator.com",
    "lobste.rs",
    "html.duckduckgo.com/html",
    "en.wikipedia.org/wiki/Intel_80386",
    "developer.mozilla.org",
    "github.com",
    "www.google.com",
    "expired.badssl.com",
    "wrong.host.badssl.com",
    "self-signed.badssl.com",
    "untrusted-root.badssl.com",
    "tls-v1-2.badssl.com",
    "http://neverssl.com/",
)

# How a load ends: the status line starts with one of these, in one of
# these colors. Anything else is still loading.
ENDINGS = (
    "Secure, time not verified |", "Secure |", "Not secure", "Secure connection refused",
    "Cannot show", "The server answered", "The server did not answer", "Page exceeds",
    "Too many redirects", "Redirect blocked", "Blocked:", "The address was not found",
    "The name server did not answer", "The name cannot be looked up", "The connection",
    "The request does not fit", "Script error", "Scripts stopped", "Scripts did not run",
    "HTTPS unavailable", "Invalid or unsupported address", "The page is larger", "The answer was cut short",
    "Not a valid HTTP answer", "Connection refused", "Secure connection failed", "No network",
    "No usable clock", "Too many name lookups", "Unsupported address", "Address exceeds",
    "Page not available", "This browser may not use the network",
)
COLORS = (MUTED, ERROR, ACCENT, MENU)
LOADING_SECONDS = 90


def read_row(frame, x, y, fg, limit=150):
    """The text drawn from (x, y) in color fg, cell by cell, until a gap."""
    out, blanks = [], 0
    for i in range(limit):
        bits = tuple(sum(1 << col for col in range(8) if pixel(frame, x + i * 8 + col, y + row) == fg)
                     for row in range(8))
        if not any(bits):
            blanks += 1
            if blanks > 2:
                break
            out.append(" ")
            continue
        blanks = 0
        try:
            out.append(chr(32 + GLYPHS.index(bits)))
        except ValueError:
            out.append("?")
    return "".join(out).rstrip()


def find_ending(frame):
    for text in ENDINGS:
        for color in COLORS:
            pos = glyph_text_origin(frame, text, color, 1)
            if pos:
                return pos, color
    return None


class Scenario:
    def __init__(self, sites, out):
        self.sites, self.out, self.rows = sites, out, []
        self.origin = None

    def prepare(self, _disk, temp):
        self.temp = temp

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on", "-nic", "user,model=e1000"]

    def exercise(self, shot, q, type_text, key):
        try:
            self._exercise(shot, q, type_text, key)
        except RuntimeError:
            q("screendump", filename=str(self.out / "survey-failed.ppm"))
            raise

    def _exercise(self, shot, q, type_text, key):
        found = browser_offline_test.browser_origin

        def origin(frame, require_active=False):
            # A web page's title is not known in advance: once the window
            # was found on a kos:/ page, it stays where it is (maximized).
            # A page title may hold a kos:/ title ("...Without JavaScript"):
            # the known origin is checked first.
            if not self.origin:
                return found(frame, require_active)
            x, y = self.origin
            stripe = browser_offline_test.ACTIVE_STRIPE if require_active else None
            row = [pixel(frame, x + dx, y) for dx in range(0, 300, 10)]
            ok = all(p == stripe for p in row) if stripe else all(
                p in (browser_offline_test.ACTIVE_STRIPE, browser_offline_test.INACTIVE_STRIPE) for p in row)
            return self.origin if ok else None
        browser_offline_test.browser_origin = origin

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

        def go(address):
            enter_address(shot, type_text, key, address, lambda: park_browser_pointer(q),
                          focus_browser=lambda o: click(o[0] + 140, o[1] - 10),
                          clear_address=lambda: clear_address_chord(q))

        _, h, _ = shot()
        click(38, h - 10)
        x, y = wait(lambda: glyph_text_origin(shot(), "KOs Browser", MENU, 1), "desktop entry")
        click(x + 19, y + 3)
        wait(lambda: glyph_text_origin(shot(), "Start page", ACCENT, 1), "browser start page")
        self.origin = found(shot())

        for n, address in enumerate(self.sites, 1):
            go("kos:/home")
            wait(lambda: glyph_text_origin(shot(), "Ready | kos:/ page", MUTED, 1), "back to kos:/home", 30)
            started = time.monotonic()
            go(address)
            end = None
            while time.monotonic() - started < LOADING_SECONDS:
                end = find_ending(shot())
                if end:
                    break
                time.sleep(1)
            time.sleep(3)          # scripts, a second frame
            frame = shot()
            end = find_ending(frame) or end
            seconds = round(time.monotonic() - started, 1)
            status = read_row(frame, end[0][0], end[0][1], end[1]) if end else "(still loading)"
            ox, oy = self.origin
            title = read_row(frame, ox + 12, oy + 68, ACCENT, 60)
            if title == "Start page":     # no page came: the start page is still there
                title = ""
            image = self.out / f"site-{n:02d}.ppm"
            q("screendump", filename=str(image))
            row = {"address": address, "status": status, "title": title, "seconds": seconds,
                   "screenshot": image.name}
            self.rows.append(row)
            print(json.dumps(row), flush=True)
        # Still alive afterwards
        go("kos:/home")
        wait(lambda: glyph_text_origin(shot(), "Ready | kos:/ page", MUTED, 1), "browser still answers", 30)


def table(rows):
    lines = ["| Address | Status line | Title |", "| --- | --- | --- |"]
    for r in rows:
        cells = [r["address"], r["status"], r["title"]]
        lines.append("| " + " | ".join(c.replace("|", "\\|") for c in cells) + " |")
    return "\n".join(lines) + "\n"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    ap.add_argument("--out", type=Path, default=Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp")) / "browser-sites")
    ap.add_argument("sites", nargs="*")
    args = ap.parse_intermixed_args()
    args.out.mkdir(parents=True, exist_ok=True)
    scenario = Scenario(args.sites or SITES, args.out)
    with tempfile.TemporaryDirectory(prefix="browser-sites-") as root:
        trusted = authorized_iso(args.iso.resolve(strict=True), Path(root))
        with tempfile.TemporaryDirectory(prefix="browser-sites-vm-") as vm:
            run(trusted, args.disk.resolve(strict=True), True, Path(vm), scenario=scenario)
    (args.out / "sites.json").write_text(json.dumps(scenario.rows, indent=1) + "\n")
    (args.out / "sites.md").write_text(table(scenario.rows))
    print(table(scenario.rows), flush=True)


if __name__ == "__main__":
    main()
