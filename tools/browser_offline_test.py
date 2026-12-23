#!/usr/bin/env python3
"""Drive the packaged Ring 3 browser through the desktop and QMP."""
import os
import re
import subprocess
from pathlib import Path
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import pixel, wait
import kos_keys
import shell_scrollback_test as screen_helpers
from shell_scrollback_test import glyph_text_origin, run

ACCENT = bytes.fromhex("7cead9")
LINK = bytes.fromhex("a2c8ff")
MUTED = bytes.fromhex("96a8c0")
MENU = bytes.fromhex("e2e8f0")
ERROR = bytes.fromhex("ffae9f")
BORDER = bytes.fromhex("587ea1")
BACKGROUND = bytes.fromhex("22344d")


class Browser:
    def prepare(self, disk, work):
        self.work = work
        desktop = subprocess.check_output(["mtype", "-i", str(disk), "::/usr/share/desktop/BROWSER.DES"])
        assert b"Exec=/bin/browser.uelf" in desktop and b"builtin:browser" not in desktop
        self.image = subprocess.check_output(["mtype", "-i", str(disk), "::/bin/browser.uelf"])
        assert self.image[:7] == b"\x7fELF\x01\x01\x01"
        assert subprocess.run(["mdir", "-i", str(disk), "::/bin/browser.elf"],
                              capture_output=True).returncode != 0
        # A byte-identical private copy has no manifest identity.
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)
        copy = work / "browser.uelf"
        copy.write_bytes(self.image)
        subprocess.run(["mcopy", "-i", str(disk), str(copy), "::/home/users/0/browser.uelf"], check=True)

    def qemu_args(self, work):
        return []

    def exercise(self, shot, q, type_text, key):
        def shown(value, fg, seconds=20, scale=1):
            return wait(lambda: glyph_text_origin(shot(), value, fg, scale), value, seconds)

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

        def address(s):
            key("ctrl", "l")
            for part in s.split(":")[:-1]:
                type_text(part)
                key(*kos_keys.keys(":"))
            type_text(s.split(":")[-1])
            key("ret")

        def command(s):
            type_text(s)
            key("ret")

        _, h, _ = shot()
        click(38, h - 10)
        x, y = shown("KOs Browser", MENU)
        click(x + 19, y + 3)
        shown("Start page", ACCENT)
        key("tab")
        key("ret")
        gx, gy = shown("Offline guide", ACCENT)
        def band_width():
            frame = shot()
            left, y = gx - 12 + 10, gy + 15
            run = 0
            while run <= 274 and pixel(frame, left + run, y) == BORDER:
                run += 1
            if run and pixel(frame, left + 3, y + 3) == BACKGROUND:
                return run
            return 0
        wait(lambda: band_width() == 274, "wide viewport reference (border + background)")
        key("f6")
        wait(lambda: band_width() == 184, "narrow viewport reference (border + background)")
        key("f6")
        wait(lambda: band_width() == 274, "restored wide layout")
        assert not glyph_text_origin(shot(), "Read about the browser", LINK, 2)
        key("pgdn")
        wait(lambda: band_width() < 10, "page down scrolls the top of the card away")
        key("end")
        x, y = shown("Read about the browser", LINK, scale=2)
        click(x + 14, y + 3)
        shown("About KOs Browser", ACCENT)
        key("alt", "left")
        shown("Offline guide", ACCENT)
        key("alt", "right")
        shown("About KOs Browser", ACCENT)
        key("f5")
        shown("Reloaded", MUTED)

        # Send Esc immediately after F5, without depending on screenshot timing.
        for press in ("f5", "esc"):
            q("send-key", keys=[{"type": "qcode", "data": press}], **{"hold-time": 30})
            time.sleep(0.05)
        shown("Stopped", MUTED)
        address("https://example.com/")
        shown("Internet disabled", ERROR)
        shown("About KOs Browser", ACCENT)
        address("file:///home/test")
        shown("Invalid or unsupported address", ERROR)
        address("kos:/missing")
        shown("Page not available", ERROR)
        address("kos:/media")
        shown("Local media", ACCENT)
        def two_images():
            w, h, rgb = shot()
            png = rgb.find(bytes((42,166,112))*20)
            if png < 0 or png % 3:
                return False
            y = png // (w*3)
            return any(all(abs(a-b) <= 8 for a,b in zip(pixel((w,h,rgb), x, y), (245,183,64)))
                       for x in range(png//3 % w + 65, min(w, png//3 % w + 160)))
        wait(two_images, "PNG and JPEG on the same scanline")
        latin_source = (Path(__file__).resolve().parents[1] / "kernel/user/web_font.c").read_text()
        latin_row = next(line for line in latin_source.splitlines() if "// U+00F3 " in line)
        replacement = tuple(int(b,16) for b in re.findall(r"0x[0-9A-Fa-f]{2}", latin_row))
        assert len(replacement) == 8
        index = ord("?")-32
        original = screen_helpers.GLYPHS[index]
        try:
            screen_helpers.GLYPHS[index] = replacement
            shown("Canci?n", bytes.fromhex("e9f0fd"), scale=2)
        finally:
            screen_helpers.GLYPHS[index] = original
        key("end")
        shown("Imagen invalida", bytes.fromhex("e9f0fd"), scale=2)
        shown("Imagen demasiado grande", bytes.fromhex("e9f0fd"), scale=2)
        shown("Imagen ausente", bytes.fromhex("e9f0fd"), scale=2)
        address("kos:/home")
        x, y = shown("Start page", ACCENT)
        click(x - 12 + 320 - 11, y - 68 - 11)
        wait(lambda: not glyph_text_origin(shot(), "Start page", ACCENT, 1),
             "close button removes browser window")
        time.sleep(0.35)
        command("/home/users/0/browser.uelf")
        wait(lambda: glyph_text_origin(shot(), "missing or unmarked KCC build"), "private homonym denied")
        command("browser --help")
        wait(lambda: glyph_text_origin(shot(), "Ring 3 (CPL3)"), "actual CPL3 in terminal")
        command("browser")
        shown("Start page", ACCENT)
        address("kos:/media")
        shown("Local media", ACCENT)
        wait(two_images, "same PNG and JPEG from terminal launch")
        key("alt", "left")
        x, y = shown("Start page", ACCENT)
        click(x - 12 + 320 - 11, y - 68 - 11)
        wait(lambda: not glyph_text_origin(shot(), "Start page", ACCENT, 1),
             "terminal browser closes cleanly")
        time.sleep(0.4)
        command("/bin/browser.uelf")
        shown("Start page", ACCENT)
        address("kos:/guide")
        shown("Offline guide", ACCENT)
        key("alt", "left")
        x, y = shown("Start page", ACCENT)
        click(x - 12 + 320 - 11, y - 68 - 11)
        wait(lambda: not glyph_text_origin(shot(), "Start page", ACCENT, 1),
             "absolute path browser closes cleanly")
        time.sleep(0.4)
        command("echo browserdone")
        wait(lambda: glyph_text_origin(shot(), "browserdone"), "shell alive after close", 20)


class BrowserInvalid(Browser):
    def __init__(self, mode):
        self.mode = mode

    def prepare(self, disk, work):
        super().prepare(disk, work)
        if self.mode == "missing":
            subprocess.run(["mdel", "-i", str(disk), "::/bin/browser.uelf"], check=True)
        else:
            # Valid but unrelated protected executable, not just malformed data.
            replacement = work / "foreign.uelf"
            foreign = subprocess.check_output(["mtype", "-i", str(disk), "::/bin/traceroute.uelf"])
            assert foreign != self.image and foreign[:7] == b"\x7fELF\x01\x01\x01"
            replacement.write_bytes(foreign)
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(replacement), "::/bin/browser.uelf"], check=True)

    def exercise(self, shot, q, type_text, key):
        marker = "install matching /bin/browser.uelf"
        def command(line):
            type_text("clear")
            key("ret")
            wait(lambda: not glyph_text_origin(shot(), marker), "clean shell")
            type_text(line)
            key("ret")
            wait(lambda: glyph_text_origin(shot(), marker), "untrusted browser rejected")
            assert not glyph_text_origin(shot(), "Start page", ACCENT, 1)

        command("browser")
        command("/bin/browser.uelf")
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
        _, h, _ = shot()
        click(38, h - 10)
        x, y = wait(lambda: glyph_text_origin(shot(), "KOs Browser", MENU, 1), "desktop entry")
        click(x + 19, y + 3)
        wait(lambda: "[WM] browser launch failed: browser: " + marker in
             (self.work / "serial.log").read_text(errors="replace"), "desktop verifies installed ELF")
        assert not glyph_text_origin(shot(), "Start page", ACCENT, 1)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: browser_offline_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in ([os.environ["KOS_QEMU_CPUS"]] if "KOS_QEMU_CPUS" in os.environ else ["1", "4"]):
        os.environ["KOS_QEMU_CPUS"] = cpus
        with tempfile.TemporaryDirectory(prefix="kos-browser-ui-") as work:
            run(iso, seed, True, Path(work), scenario=Browser())
        print(f"Protected offline browser: PASS ({cpus} vCPU, desktop/name/path, media, history and close)", flush=True)
        for mode in ("foreign", "missing"):
            with tempfile.TemporaryDirectory(prefix="kos-browser-integrity-") as work:
                run(iso, seed, True, Path(work), scenario=BrowserInvalid(mode))
            print(f"Protected offline browser {mode}: PASS ({cpus} vCPU, name/path/desktop denied)", flush=True)
