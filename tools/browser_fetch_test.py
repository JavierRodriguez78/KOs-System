#!/usr/bin/env python3
"""A web page's own scripts and fetches, between two origins (#172).

Needs the lab build (-DKOS_WEB_FETCH_LAB=ON), where KOs Browser may reach two
QEMU guestfwd fixtures (tools/browser_fetch_fixture.py) that stand in for two
web origins: http://10.0.2.100 (A) and http://10.0.2.101 (B). The normal
image never reaches the local network.

Opens A's page from the desktop and reads it:
  - its own external script ran, the one from B did not;
  - fetch() of A answers, of B is refused, and so is a redirect from A to B,
    while a redirect within A is followed;
  - an aborted fetch rejects with AbortError;
  - B's log shows that the browser asked it nothing: refused before the network.
Then a page with a request that never ends: leaving it for kos:/home must close
that connection (A's log says so) and the browser stays usable.

usage: browser_fetch_test.py ISO DISK.img
"""
from pathlib import Path
import argparse
import os
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
import browser_offline_test
from browser_offline_test import ACCENT, ERROR, MENU, MUTED, clear_address_chord, enter_address, park_browser_pointer
from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin, run

PAPER_INK = bytes.fromhex("111111")   # web_author: body{color:#111111}
browser_offline_test.TITLES.extend(["Fetch lab", "Leaving lab"])
FIXTURE = Path(__file__).resolve().with_name("browser_fetch_fixture.py")

LINES = (
    "External script: lib.js ran",
    "Other-origin script: not run",
    "Same origin: 7 apples",
    "Other origin: refused (TypeError)",
    "Redirect to other origin: refused (TypeError)",
    "Same-origin redirect: 7 apples, redirected",
    "Abort: refused (AbortError)",
)


class Scenario:
    def prepare(self, _disk, temp):
        self.log = Path(temp) / "fixtures.log"
        self.log.write_text("")

    def qemu_args(self, _temp):
        cmd = f"python3 -B {FIXTURE}"
        # rdseed: the TCP client picks its port and sequence number from entropy
        return ["-cpu", "max,rdseed=on,hypervisor=on", "-netdev", f"user,id=fetch,restrict=on,"
                           f"guestfwd=tcp:10.0.2.100:80-cmd:{cmd} A {self.log},"
                           f"guestfwd=tcp:10.0.2.101:80-cmd:{cmd} B {self.log}",
                "-device", "e1000,netdev=fetch"] + (
                    ["-object", f"filter-dump,id=dump,netdev=fetch,file={os.environ['KOS_FETCH_PCAP']}"]
                    if os.environ.get("KOS_FETCH_PCAP") else [])

    def exercise(self, shot, q, type_text, key):
        try:
            self._exercise(shot, q, type_text, key)
        except RuntimeError:
            evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp"))
            evidence.mkdir(parents=True, exist_ok=True)
            q("screendump", filename=str(evidence / "kos-browser-fetch-failed.ppm"))
            print("fixture log:\n" + self.log.read_text(), flush=True)
            serial = self.log.with_name("serial.log")
            if serial.exists():
                (evidence / "kos-browser-fetch-serial.log").write_bytes(serial.read_bytes())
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

        def page_text(text):
            return glyph_text_origin(shot(), text, PAPER_INK, 2) or glyph_text_origin(shot(), text, PAPER_INK, 1)

        _, h, _ = shot()
        click(38, h - 10)
        x, y = wait(lambda: glyph_text_origin(shot(), "KOs Browser", MENU, 1), "desktop entry")
        click(x + 19, y + 3)
        wait(lambda: glyph_text_origin(shot(), "Start page", ACCENT, 1), "browser start page")

        go("http://10.0.2.100/")
        wait(lambda: glyph_text_origin(shot(), "Fetch lab", ACCENT, 1), "A's page title", 60)
        for line in LINES:
            wait(lambda: page_text(line), line, 60)
            print(f"{line}: PASS", flush=True)
        # http:// is Not secure: the whole status line in the warning color
        wait(lambda: glyph_text_origin(shot(), "Not secure | 10.0.2.100 | 3 scripts ran, 1 not run", ERROR, 1),
             "status: scripts", 20)
        asked_b = [l for l in self.log.read_text().splitlines() if l.startswith("B ")]
        if asked_b:
            raise RuntimeError(f"the browser asked the other origin: {asked_b}")
        print("other origin never asked: PASS", flush=True)

        go("http://10.0.2.100/leave")
        wait(lambda: page_text("Request: open"), "a request left open", 60)
        wait(lambda: "A GET /slow?leave" in self.log.read_text(), "the open request reached A", 30)
        go("kos:/home")
        wait(lambda: glyph_text_origin(shot(), "Ready | kos:/ page", MUTED, 1), "back to kos:/home")
        wait(lambda: "A closed /slow?leave" in self.log.read_text(), "leaving closed the request", 30)
        print("leaving the page cancelled its request: PASS", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="browser-fetch-") as root:
        trusted = authorized_iso(args.iso.resolve(strict=True), Path(root))   # entropy=rdseed-vm
        with tempfile.TemporaryDirectory(prefix="browser-fetch-vm-") as vm:
            run(trusted, args.disk.resolve(strict=True), True, Path(vm), scenario=Scenario())
    print("Browser fetch (own scripts, same-origin fetch, other origin and redirects refused, abort, "
          "cancel on leaving): PASS", flush=True)


if __name__ == "__main__":
    main()
