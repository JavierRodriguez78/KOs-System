#!/usr/bin/env python3
"""The browser's read-only HTTPS navigation against the real Internet (#171).

Boots the normal image with entropy=rdseed-vm and QEMU's user network, opens
KOs Browser from the desktop and reads its status line:
  - a public page over TLS 1.3, verified against Mozilla's roots (KCA2) with
    the RTC as the clock (no utc_reference= here): "Secure, time not verified";
  - the same page typed as http://: "Not secure";
  - an expired certificate and a TLS 1.2-only server: refused, never a fallback;
  - the host behind the gateway (10.0.2.2) and a port other than 80/443: blocked.
Needs Internet access; not part of CI.

usage: browser_https_test.py ISO DISK.img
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
from browser_offline_test import (ACCENT, ERROR, MENU, MUTED, clear_address_chord, enter_address,
                                  park_browser_pointer)
from context_menu_test import wait
from shell_scrollback_test import glyph_text_origin, run

PAPER_INK = bytes.fromhex("111111")   # web_author: body{color:#111111}
browser_offline_test.TITLES.append("Example Domain")

# (address typed, status line shown, its color, text in the page or None)
CASES = (
    ("www.example.org", "Secure, time not verified | www.example.org | TLSv1.3", ERROR, "This domain is for use"),
    ("http://www.example.org/", "Not secure | www.example.org", ERROR, "This domain is for use"),
    ("expired-ecc-dv.ssl.com", "Not secure: the certificate has expired", ERROR, None),
    ("tls-v1-2.badssl.com", "Secure connection refused", ERROR, None),
    ("http://10.0.2.2/", "Blocked: the browser reaches only public web servers", ERROR, None),
    ("https://www.example.org:8443/", "Blocked: the browser reaches only public web servers", ERROR, None),
)


class Scenario:
    def prepare(self, _disk, temp):
        self.temp = temp

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on", "-nic", "user,model=e1000"]

    def exercise(self, shot, q, type_text, key):
        try:
            self._exercise(shot, q, type_text, key)
        except RuntimeError:
            evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp"))
            evidence.mkdir(parents=True, exist_ok=True)
            q("screendump", filename=str(evidence / "kos-browser-https-failed.ppm"))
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

        _, h, _ = shot()
        click(38, h - 10)
        x, y = wait(lambda: glyph_text_origin(shot(), "KOs Browser", MENU, 1), "desktop entry")
        click(x + 19, y + 3)
        wait(lambda: glyph_text_origin(shot(), "Start page", ACCENT, 1), "browser start page")

        for address, status, color, page in CASES:
            enter_address(shot, type_text, key, address, lambda: park_browser_pointer(q),
                          focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                          clear_address=lambda: clear_address_chord(q))
            wait(lambda: glyph_text_origin(shot(), status, color, 1), f"{address}: {status}", 90)
            if page:
                # The page itself, black on white, and its <title> above it
                wait(lambda: glyph_text_origin(shot(), "Example Domain", ACCENT, 1), f"{address}: title", 10)
                wait(lambda: glyph_text_origin(shot(), page, PAPER_INK, 2)
                     or glyph_text_origin(shot(), page, PAPER_INK, 1), f"{address}: page text", 10)
            print(f"{address}: {status}: PASS", flush=True)
        # Still alive and local pages still open
        enter_address(shot, type_text, key, "kos:/home", lambda: park_browser_pointer(q),
                      focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                      clear_address=lambda: clear_address_chord(q))
        wait(lambda: glyph_text_origin(shot(), "Ready | kos:/ page", MUTED, 1), "back to kos:/home")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="browser-https-") as root:
        trusted = authorized_iso(args.iso.resolve(strict=True), Path(root))
        with tempfile.TemporaryDirectory(prefix="browser-https-vm-") as vm:
            run(trusted, args.disk.resolve(strict=True), True, Path(vm), scenario=Scenario())
    print("Browser HTTPS (secure, not secure, expired, TLS 1.2 refused, private and odd ports blocked): PASS",
          flush=True)


if __name__ == "__main__":
    main()
