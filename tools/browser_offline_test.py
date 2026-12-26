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
INK = bytes.fromhex("e9f0fd")
ACTIVE_STRIPE = bytes.fromhex("37bfae")
INACTIVE_STRIPE = bytes.fromhex("435169")
CHROME = bytes.fromhex("121c2c")
ADDRESS_FOCUS = bytes.fromhex("315070")
SMALL_WIDTH = 320          # the layout's own size; the window opens maximized
# Page titles that locate the browser's client (browser_https_test.py adds its own)
TITLES = ["Start page", "Offline guide", "About KOs Browser", "Local media", "JavaScript",
          "A page its scripts change", "A script that never ends", "A script that fills its memory",
          "A script with an error"]


def client_width(frame, x, y):
    """The browser's client width: its chrome row runs to the right edge."""
    width = frame[0]
    right = max((i for i in range(x, width) if pixel(frame, i, y + 4) == CHROME), default=x)
    return right - x + 1


def browser_origin(frame, require_active=False):
    """Locate a real visible browser client, optionally requiring keyboard focus."""
    width, height, _ = frame
    for title in TITLES:
        pos = glyph_text_origin(frame, title, ACCENT, 1)
        if pos is None:
            continue
        x, y = pos[0] - 12, pos[1] - 68
        if not (x >= 0 and y >= 0 and x + SMALL_WIDTH <= width and y + 34 < height):
            continue
        cw = client_width(frame, x, y)
        # The QEMU mouse pointer may cover a few pixels of either stripe row.
        # The inactive stripe is a different color across the full client.
        if cw < SMALL_WIDTH:
            continue
        stripes = (ACTIVE_STRIPE,) if require_active else (ACTIVE_STRIPE, INACTIVE_STRIPE)
        if (any(all(sum(pixel(frame, x + dx, y + row) == color
                        for dx in range(cw)) >= cw - 20 for row in (0, 1))
                for color in stripes)
                and sum(pixel(frame, x + dx, y + 4) == CHROME
                        for dx in range(cw)) >= cw - 20):
            return x, y
    return None


def active_browser_origin(frame):
    """Guest FOCUS_IN paints the active stripe."""
    return browser_origin(frame, require_active=True)


def focused_address_is(frame, value):
    """Prove clear/focus and every typed glyph, including no extra characters."""
    if len(value) >= 35 or any(not 32 <= ord(ch) < 128 for ch in value):
        raise ValueError("address fixture exceeds the visible field")
    origin = active_browser_origin(frame)
    if origin is None:
        return False
    x, y = origin
    if pixel(frame, x + 12, y + 10) != ADDRESS_FOCUS:
        return False
    # The underline locates the actual cursor. Exact glyph/background checks
    # reject a partial URL, an appended URL, or an unfocused stale frame.
    if not all(pixel(frame, x + 18 + len(value) * 8 + dx, y + 26) == ACCENT
               for dx in range(7)):
        return False
    glyphs = [screen_helpers.GLYPHS[ord(ch) - 32] for ch in value]
    for row in range(8):
        for col in range(35 * 8):
            idx, bit = divmod(col, 8)
            ink = idx < len(glyphs) and glyphs[idx][row] & (1 << bit)
            if pixel(frame, x + 18 + col, y + 17 + row) != (INK if ink else ADDRESS_FOCUS):
                return False
    return True


def park_browser_pointer(q):
    """Keep the guest mouse sprite away from screenshot assertions.

    The compositor paints the pointer over the client surface. An exact
    address glyph or underline check must not mistake that sprite for a
    failed Ctrl+L. Move it outside the test windows without clicking.
    """
    q("input-send-event", events=[
        {"type": "abs", "data": {"axis": "x", "value": 0}},
        {"type": "abs", "data": {"axis": "y", "value": 0}},
    ])


def focused_shell_origin(frame):
    """Find the fixture's single terminal tab with its *live* root prompt."""
    width, _, rgb = frame
    needle = screen_helpers.TAB_ACCENT * (screen_helpers.TAB_WIDTH - 1)
    at = rgb.find(needle)
    while at >= 0:
        if at % 3 == 0:
            origin = (at // 3 % width, at // 3 // width)
            if screen_helpers.focused_terminal_input(frame, origin, 0, ""):
                return origin
        at = rgb.find(needle, at + 1)
    return None


def submit_browser_shell_command(shot, type_text, key, value, park_pointer):
    park_pointer()
    origin = wait(lambda: focused_shell_origin(shot()), "live terminal prompt")
    screen_helpers.submit_terminal_command(shot, type_text, key, origin, 0, value)


def clear_address_chord(q):
    """Send real Ctrl+L, with modifier and letter as separate ordered events."""
    def event(name, down):
        q("input-send-event", events=[{"type": "key", "data": {
            "key": {"type": "qcode", "data": name}, "down": down}}])
    event("ctrl", True)
    try:
        # Keep the modifier down across the letter's make and break events.
        time.sleep(0.13)
        event("l", True)
        try:
            time.sleep(0.13)
        finally:
            event("l", False)
    finally:
        event("ctrl", False)


def cancel_reload(q):
    """Queue reload and cancellation as real ordered keys in one QMP request.

    The guest's local reload deadline is 180 ms of guest uptime. Host sleeps
    or separate QMP requests can exceed it when the runner is descheduled.
    Send the complete two-key sequence together; still require Stopped from
    the browser afterwards, never silently accept a reload that completed.
    """
    q("input-send-event", events=[
        {"type": "key", "data": {"key": {"type": "qcode", "data": name},
                                  "down": down}}
        for name in ("f5", "esc") for down in (True, False)
    ])


def enter_address(shot, type_text, key, value, park_pointer, focus_browser=None, clear_address=None):
    park_pointer()
    if focus_browser is not None:
        origin = wait(lambda: browser_origin(shot()), "visible browser client")
        # A painted active stripe can lag the actual window manager focus.
        # Bring the intended browser forward through its titlebar explicitly,
        # without touching the field or triggering navigation.
        focus_browser(origin)
        park_pointer()
        wait(lambda: active_browser_origin(shot()) == origin, "active browser keyboard focus")
    else:
        origin = wait(lambda: active_browser_origin(shot()), "active browser keyboard focus")
    # Require fresh focus after the click; never blindly send a second chord.
    wait(lambda: active_browser_origin(shot()) == origin, "stable active browser focus")
    if clear_address is not None:
        clear_address()
    else:
        key("ctrl", "l")
    wait(lambda: focused_address_is(shot(), ""), "Ctrl+L cleared and focused the address field")
    # Verify each actual echoed glyph and the cursor before sending another.
    # Preserve the Spanish keyboard mapping for the URL separator.
    for index, character in enumerate(value, 1):
        if character == ":":
            key(*kos_keys.keys(":"))
        else:
            type_text(character)
        wait(lambda: focused_address_is(shot(), value[:index]),
             "exact typed address before Enter: " + value[:index])
    key("ret")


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
        try:
            self._exercise(shot, q, type_text, key)
        except RuntimeError:
            # Keep the real guest framebuffer in hosted CI evidence; a timeout
            # alone cannot distinguish lost input, focus and glyph occlusion.
            evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp"))
            evidence.mkdir(parents=True, exist_ok=True)
            q("screendump", filename=str(evidence / "kos-browser-offline-failed.ppm"))
            raise

    def _exercise(self, shot, q, type_text, key):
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
            park_browser_pointer(q)

        def address(s):
            enter_address(shot, type_text, key, s, lambda: park_browser_pointer(q),
                          focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                          clear_address=lambda: clear_address_chord(q))

        def command(s):
            submit_browser_shell_command(shot, type_text, key, s, lambda: park_browser_pointer(q))

        _, h, _ = shot()
        click(38, h - 10)
        x, y = shown("KOs Browser", MENU)
        click(x + 19, y + 3)
        sx, sy = shown("Start page", ACCENT)
        # Maximized: the window fills the work area, the screen's width
        frame = shot()
        cw = client_width(frame, sx - 12, sy - 68)
        assert cw > SMALL_WIDTH and cw >= frame[0] - 2 - 2, (cw, frame[0])
        print(f"maximized browser: client width {cw} of a {frame[0]}-pixel screen", flush=True)
        wide = min(cw - 46, 1280)
        key("tab")
        key("ret")
        gx, gy = shown("Offline guide", ACCENT)
        def band_width():
            frame = shot()
            left, y = gx - 12 + 10, gy + 15
            run = 0
            while run <= wide and pixel(frame, left + run, y) == BORDER:
                run += 1
            if run and pixel(frame, left + 3, y + 3) == BACKGROUND:
                return run
            return 0
        wait(lambda: band_width() == wide, "wide viewport reference (border + background)")
        key("f6")
        wait(lambda: band_width() == 184, "narrow viewport reference (border + background)")
        key("f6")
        wait(lambda: band_width() == wide, "restored wide layout")
        # The maximized window shows the whole guide; narrowed, it scrolls
        key("f6")
        wait(lambda: band_width() == 184, "narrow layout for the scrolling checks")
        # Narrowed, the link wraps: "Read about the" / "browser"
        assert not glyph_text_origin(shot(), "Read about the", LINK, 2)
        key("pgdn")
        wait(lambda: band_width() < 10, "page down scrolls the top of the card away")
        key("end")
        x, y = shown("Read about the", LINK, scale=2)
        click(x + 14, y + 3)
        shown("About KOs Browser", ACCENT)
        key("f6")                                   # back to the wide layout
        key("alt", "left")
        shown("Offline guide", ACCENT)
        key("alt", "right")
        shown("About KOs Browser", ACCENT)
        key("f5")
        shown("Reloaded", MUTED)

        # Preserve the strict cancellation assertion. Queue both keys in one
        # input transaction so host scheduling cannot leave a gap between them.
        wait(lambda: active_browser_origin(shot()), "browser active before cancellation")
        cancel_reload(q)
        shown("Stopped", MUTED)
        address("https://example.com/")
        shown("HTTPS unavailable", ERROR)          # no trusted entropy in this boot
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
        click(x - 12 + cw - 11, y - 68 - 11)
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
        click(x - 12 + cw - 11, y - 68 - 11)
        wait(lambda: not glyph_text_origin(shot(), "Start page", ACCENT, 1),
             "terminal browser closes cleanly")
        time.sleep(0.4)
        command("/bin/browser.uelf")
        shown("Start page", ACCENT)
        address("kos:/guide")
        shown("Offline guide", ACCENT)
        key("alt", "left")
        x, y = shown("Start page", ACCENT)
        click(x - 12 + cw - 11, y - 68 - 11)
        wait(lambda: not glyph_text_origin(shot(), "Start page", ACCENT, 1),
             "absolute path browser closes cleanly")
        time.sleep(0.4)
        command("echo browserdone")
        wait(lambda: glyph_text_origin(shot(), "browserdone"), "shell alive after close", 20)


class BrowserRendererKill(Browser):
    """Each page is drawn by its own renderer process (#171): killing it
    leaves the browser and the desktop alive, and F5 starts a new one."""

    def exercise(self, shot, q, type_text, key):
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

        def renderers():
            log = (self.work / "serial.log").read_text(errors="replace")
            return re.findall(r"web: renderer 0x([0-9a-f]{8}) for document (\d+)\n", log)

        def taskbar(label):
            w, h, _ = shot()
            pos = wait(lambda: (lambda p: p if p and p[1] > h - 20 else None)(
                glyph_text_origin(shot(), label, MENU, 1)), f"taskbar button {label}")
            click(pos[0] + 8, pos[1] + 3)

        _, h, _ = shot()
        click(38, h - 10)
        x, y = wait(lambda: glyph_text_origin(shot(), "KOs Browser", MENU, 1), "desktop entry")
        click(x + 19, y + 3)
        wait(lambda: glyph_text_origin(shot(), "Start page", ACCENT, 1), "start page from a renderer")
        started = wait(renderers, "the renderer's start on the serial line")
        pid = started[-1][0]
        assert pid != "00000000", started
        # The terminal, behind the maximized browser: kill the page's renderer
        taskbar("Shell")
        submit_browser_shell_command(shot, type_text, key, "kill 0x" + pid, lambda: park_browser_pointer(q))
        taskbar("KOs Browser")
        wait(lambda: glyph_text_origin(shot(), "The page stopped", ERROR, 1), "browser alive, renderer ended")
        assert len(renderers()) == len(started), "no renderer is started behind the user's back"
        wait(lambda: active_browser_origin(shot()), "browser focused again")
        key("f5")
        wait(lambda: glyph_text_origin(shot(), "Reloaded", MUTED, 1), "F5 draws the page again")
        wait(lambda: glyph_text_origin(shot(), "Start page", ACCENT, 1), "the page's title again")
        again = renderers()
        assert len(again) == len(started) + 1 and again[-1][0] != pid, again


class BrowserScripts(Browser):
    """Pages run their inline scripts in their renderer (#162): the language
    check passes, and a script past the page's time or memory stops alone,
    while the browser and the desktop keep answering."""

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

        def shown(value, fg, seconds=20):
            return wait(lambda: glyph_text_origin(shot(), value, fg, 1), value, seconds)

        def address(s):
            enter_address(shot, type_text, key, s, lambda: park_browser_pointer(q),
                          focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                          clear_address=lambda: clear_address_chord(q))

        def renderers():
            log = (self.work / "serial.log").read_text(errors="replace")
            return re.findall(r"web: renderer 0x([0-9a-f]{8}) for document (\d+)\n", log)

        _, h, _ = shot()
        click(38, h - 10)
        x, y = shown("KOs Browser", MENU)
        click(x + 19, y + 3)
        shown("Start page", ACCENT)
        # The language check of kos:/javascript: one script, run to its end
        address("kos:/javascript")
        shown("JavaScript", ACCENT)
        shown("Ready | kos:/ page | 1 script ran", MUTED)
        # A loop stops at the page's 2 seconds; the page stays
        address("kos:/javascript-loop")
        shown("A script that never ends", ACCENT)
        shown("Scripts stopped: they ran past the page's 2 seconds", ERROR)
        wait(lambda: glyph_text_origin(shot(), "Its loop stops at the page", bytes.fromhex("e9f0fd"), 2),
             "the page stays after its script stopped")
        # Leaving a page whose script still runs stops its renderer at once
        address("kos:/home")
        shown("Start page", ACCENT)
        before = len(renderers())
        address("kos:/javascript-loop")
        shown("running 1 script", MUTED)
        key("alt", "left")
        shown("Start page", ACCENT)
        wait(lambda: len(renderers()) == before + 2, "a new renderer for the page gone back to")
        time.sleep(3)                               # past the loop's 2 seconds: it never reports
        assert not glyph_text_origin(shot(), "Scripts stopped", ERROR, 1), "the left page's script kept running"
        assert glyph_text_origin(shot(), "Ready | kos:/ page", MUTED, 1)
        # The heap: the page's 6 MiB, nothing more
        address("kos:/javascript-memory")
        shown("A script that fills its memory", ACCENT)
        shown("Scripts stopped: they used up the page's memory", ERROR, 60)
        # A thrown error is reported with its place; the next script still runs
        address("kos:/javascript-error")
        shown("A script with an error", ACCENT)
        shown("Script error: TypeError: not a function (script 1, line 2)", ERROR)
        # The desktop answers: a command in the terminal behind the browser
        pos = wait(lambda: (lambda p: p if p and p[1] > h - 20 else None)(
            glyph_text_origin(shot(), "Shell", MENU, 1)), "taskbar button Shell")
        click(pos[0] + 8, pos[1] + 3)
        submit_browser_shell_command(shot, type_text, key, "echo scriptsdone", lambda: park_browser_pointer(q))
        wait(lambda: glyph_text_origin(shot(), "scriptsdone"), "shell answers after the scripts")


class BrowserDom(Browser):
    """#167: kos:/javascript-dom's script answers clicks, keys and timers,
    changes text and classes and greets from a local form; its links still
    work, a page whose scripts stopped stays usable, and the page left
    behind never updates the next one."""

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

        def shown(value, fg, seconds=20, scale=1):
            return wait(lambda: glyph_text_origin(shot(), value, fg, scale), value, seconds)

        def address(s):
            enter_address(shot, type_text, key, s, lambda: park_browser_pointer(q),
                          focus_browser=lambda origin: click(origin[0] + 140, origin[1] - 10),
                          clear_address=lambda: clear_address_chord(q))

        dark, field, note, alt = (bytes.fromhex(c) for c in ("111111", "767676", "ffd37a", "3a2c4f"))
        _, h, _ = shot()
        click(38, h - 10)
        x, y = shown("KOs Browser", MENU)
        click(x + 19, y + 3)
        shown("Start page", ACCENT)
        address("kos:/javascript-dom")
        shown("A page its scripts change", ACCENT)
        shown("Ready | kos:/ page | 1 script ran", MUTED)
        # DOMContentLoaded changed the text; the order of script, microtask, event and timer
        shown("Its script ran: the page answers clicks, keys and timers.", INK, scale=2)
        shown("Order: script, microtask, DOMContentLoaded, timer", INK, scale=2)
        # #172: a built-in page's fetch goes to the browser, which refuses it
        shown("Fetch: refused, blocked: not the page's origin", INK, scale=2)
        # The interval timer keeps changing the page
        shown("Timer: 2 s", INK, 10, scale=2)
        shown("Timer: 3 s", INK, 10, scale=2)
        # Clicks: the button's listener rewrites its own text
        bx, by = shown("Clicked 0 times", dark, scale=2)
        click(bx + 20, by + 8)
        bx, by = shown("Clicked 1 time", dark, scale=2)
        click(bx + 20, by + 8)
        shown("Clicked 2 times", dark, scale=2)
        # Classes: the card and the status line change colour
        cx, cy = shown("Change colours", dark, scale=2)
        click(cx + 20, cy + 8)
        shown("Its script ran: the page answers clicks, keys and timers.", note, scale=2)
        assert pixel(shot(), cx - 30, cy + 40) == alt, "the card took its new class"
        # Keys reach the page's listener once the page has the focus
        kx, ky = shown("Keys: click here, then press one", INK, scale=2)
        click(kx + 40, ky + 8)
        type_text("k")
        shown("Keys: k", INK, scale=2)
        # The local form: typed into its field, greeted by its submit listener
        fx, fy = shown("Type a name", field, scale=2)
        click(fx + 20, fy + 8)
        for character in "Ana":
            type_text(character)
        shown("Ana", dark, scale=2)
        gx, gy = shown("Say hello", dark, scale=2)
        click(gx + 20, gy + 8)
        shown("Hola, Ana!", INK, scale=2)
        assert glyph_text_origin(shot(), "Ready | kos:/ page | 1 script ran", MUTED, 1), "no script error"
        # A link still navigates; the page left behind never paints into the next
        lx, ly = shown("Back to JavaScript", LINK, scale=2)
        click(lx + 20, ly + 8)
        shown("JavaScript", ACCENT)
        shown("Ready | kos:/ page | 1 script ran", MUTED)
        time.sleep(2.5)
        assert not glyph_text_origin(shot(), "Timer:", INK, 2), "the old page's timer reached the new one"
        # Scripts stopped at their limit: the page still reads and its link works
        address("kos:/javascript-loop")
        shown("Scripts stopped: they ran past the page's 2 seconds", ERROR)
        lx, ly = shown("Back to JavaScript", LINK, scale=2)
        click(lx + 20, ly + 8)
        shown("Pages run their scripts in their own renderer", INK, scale=2)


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
            submit_browser_shell_command(shot, type_text, key, "clear", lambda: park_browser_pointer(q))
            wait(lambda: not glyph_text_origin(shot(), marker), "clean shell")
            submit_browser_shell_command(shot, type_text, key, line, lambda: park_browser_pointer(q))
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
            park_browser_pointer(q)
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
        with tempfile.TemporaryDirectory(prefix="kos-browser-renderer-") as work:
            run(iso, seed, True, Path(work), scenario=BrowserRendererKill())
        print(f"Browser renderer killed: PASS ({cpus} vCPU, browser alive, F5 starts a new renderer)", flush=True)
        with tempfile.TemporaryDirectory(prefix="kos-browser-scripts-") as work:
            run(iso, seed, True, Path(work), scenario=BrowserScripts())
        print(f"Browser scripts: PASS ({cpus} vCPU, language check, time and memory limits, cancel, errors)",
              flush=True)
        with tempfile.TemporaryDirectory(prefix="kos-browser-dom-") as work:
            run(iso, seed, True, Path(work), scenario=BrowserDom())
        print(f"Browser DOM and events: PASS ({cpus} vCPU, clicks, classes, keys, timers, local form, links)",
              flush=True)
        for mode in ("foreign", "missing"):
            with tempfile.TemporaryDirectory(prefix="kos-browser-integrity-") as work:
                run(iso, seed, True, Path(work), scenario=BrowserInvalid(mode))
            print(f"Protected offline browser {mode}: PASS ({cpus} vCPU, name/path/desktop denied)", flush=True)
