#!/usr/bin/env python3
"""KOs Browser's release check (#174), on a clean install with no Internet.

Needs the lab build (-DKOS_WEB_FETCH_LAB=ON), where the browser may reach a
QEMU guestfwd fixture (tools/browser_mvp_fixture.py) standing in for a web
site at http://10.0.2.100. The normal image never reaches the local network.

On a fresh copy of the seed disk:
  - the seed holds the verified /bin/browser.uelf and its desktop entry;
  - the desktop menu opens the browser;
  - a page is drawn with its own <style> sheet (colors only it sets, through
    a selector list; its print sheet left out);
  - clicking its link opens the next page;
  - a PDF, and a page sent gzip-compressed, give readable errors on the
    status line and leave the browser usable;
  - the isolated JavaScript demo (kos:/javascript-dom) runs its script.
Valid HTTPS needs a public server: tools/browser_https_test.py, the weekly
smoke (.github/workflows/web-smoke.yml), checks it, and
tools/browser_sites_survey.py records how real sites read.

usage: browser_mvp_test.py ISO DISK.img
"""
from pathlib import Path
import argparse
import os
import subprocess
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
import browser_offline_test
from browser_offline_test import (ACCENT, ERROR, INK, MENU, MUTED, clear_address_chord, enter_address,
                                  park_browser_pointer)
from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin, run

PAPER_INK = bytes.fromhex("111111")
LEAD = bytes.fromhex("0b6e2a")        # the page's .lead
LINK = bytes.fromhex("6a3fb5")        # the page's "a:hover, a"
browser_offline_test.TITLES.extend(["MVP lab", "Next lab page"])
FIXTURE = Path(__file__).resolve().with_name("browser_mvp_fixture.py")


class Scenario:
    def prepare(self, disk, temp):
        self.log = Path(temp) / "fixture.log"
        self.log.write_text("")
        # What a clean install ships: the verified image and its menu entry
        desktop = subprocess.check_output(["mtype", "-i", str(disk), "::/usr/share/desktop/BROWSER.DES"])
        if b"Exec=/bin/browser.uelf" not in desktop:
            raise RuntimeError("the seed's desktop entry does not start /bin/browser.uelf")
        image = subprocess.check_output(["mtype", "-i", str(disk), "::/bin/browser.uelf"])
        if image[:4] != b"\x7fELF":
            raise RuntimeError("the seed has no browser executable")
        print(f"seed: /bin/browser.uelf ({len(image)} bytes) and its desktop entry: PASS", flush=True)

    def qemu_args(self, _temp):
        cmd = f"python3 -B {FIXTURE} {self.log}"
        # rdseed: the TCP client picks its port and sequence number from entropy
        return ["-cpu", "max,rdseed=on,hypervisor=on", "-netdev",
                f"user,id=mvp,restrict=on,guestfwd=tcp:10.0.2.100:80-cmd:{cmd}",
                "-device", "e1000,netdev=mvp"]

    def exercise(self, shot, q, type_text, key):
        try:
            self._exercise(shot, q, type_text, key)
        except RuntimeError:
            evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp"))
            evidence.mkdir(parents=True, exist_ok=True)
            q("screendump", filename=str(evidence / "kos-browser-mvp-failed.ppm"))
            print("fixture log:\n" + self.log.read_text(), flush=True)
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

        def go(address):
            enter_address(shot, type_text, key, address, lambda: park_browser_pointer(q),
                          focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                          clear_address=lambda: clear_address_chord(q))

        def text(content, color):
            frame = shot()
            return glyph_text_origin(frame, content, color, 2) or glyph_text_origin(frame, content, color, 1)

        _, h, _ = shot()
        click(38, h - 10)
        x, y = wait(lambda: glyph_text_origin(shot(), "KOs Browser", MENU, 1), "desktop entry")
        click(x + 19, y + 3)
        wait(lambda: glyph_text_origin(shot(), "Start page", ACCENT, 1), "browser start page")
        print("desktop menu opens the browser: PASS", flush=True)

        go("http://10.0.2.100/")
        wait(lambda: glyph_text_origin(shot(), "MVP lab", ACCENT, 1), "the page's title", 60)
        wait(lambda: glyph_text_origin(shot(), "Not secure | 10.0.2.100", ERROR, 1), "status: Not secure", 20)
        wait(lambda: text("A page with its own style sheet.", LEAD), "its <style> sheet colors the text", 20)
        print("page drawn with its own style sheet: PASS", flush=True)

        x, y = wait(lambda: text("Open the next page", LINK), "the link, in the page's color", 20)
        click(x + 20, y + 4)
        wait(lambda: glyph_text_origin(shot(), "Next lab page", ACCENT, 1), "the linked page", 60)
        wait(lambda: text("Reached by following a link.", PAPER_INK), "the linked page's text", 20)
        print("following a link: PASS", flush=True)

        go("http://10.0.2.100/doc.pdf")
        wait(lambda: glyph_text_origin(shot(), "Cannot show application/pdf content", ERROR, 1),
             "a PDF: readable error", 60)
        print("a document it cannot show: PASS", flush=True)
        go("http://10.0.2.100/packed")
        wait(lambda: glyph_text_origin(shot(), "The server answered in a form this browser does not read",
                                       ERROR, 1), "gzip: readable error", 60)
        print("a page sent compressed: PASS", flush=True)

        go("kos:/javascript-dom")
        wait(lambda: text("Its script ran: the page answers clicks, keys and timers.", INK),
             "the isolated JavaScript demo", 60)
        print("isolated JavaScript demo: PASS", flush=True)
        go("kos:/home")
        wait(lambda: glyph_text_origin(shot(), "Ready | kos:/ page", MUTED, 1), "back to kos:/home")
        asked = [l for l in self.log.read_text().splitlines() if l]
        for wanted in ("GET / ", "GET /next ", "GET /doc.pdf ", "GET /packed "):
            if not any(l.startswith(wanted) for l in asked):
                raise RuntimeError(f"the site was not asked {wanted.strip()}: {asked}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="browser-mvp-") as root:
        trusted = authorized_iso(args.iso.resolve(strict=True), Path(root))   # entropy=rdseed-vm
        with tempfile.TemporaryDirectory(prefix="browser-mvp-vm-") as vm:
            run(trusted, args.disk.resolve(strict=True), True, Path(vm), scenario=Scenario())
    print("Browser release (clean seed, menu, page style sheet, link, readable errors, JS demo): PASS",
          flush=True)


if __name__ == "__main__":
    main()
