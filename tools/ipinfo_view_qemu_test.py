#!/usr/bin/env python3
"""Where ipinfo shows its report (kernel/docs/networking.md#ipinfo).

Boots the normal image twice with no network card and no trusted entropy,
so it needs no Internet and nothing answers: ipinfo still reports, and says
that WHOIS needs a trusted entropy source.
- Text console: the report opens in a kcurses panel (title bar, coloured
  section bar, key bar); Q gives the console back with the report printed
  in it; ipinfo --text prints plain lines and no panel.
- Graphical desktop: the report opens in its own window, not in the
  terminal; Enter (still held from launching it) does not close it, Q does,
  and the terminal takes commands again.
The layout itself: tools/tests/ipinfo_view_test.c. With the real Internet:
tools/ipinfo_rdap_test.py.

With --disabled-profile (a build without WHOIS and RDAP) the section says
that registration data is not available in this build.

usage: ipinfo_view_qemu_test.py ISO DISK.img [--disabled-profile]
"""
from pathlib import Path
import argparse
import sys
import tempfile
sys.dont_write_bytecode = True
from shell_scrollback_test import (run, glyph_text_origin, TAB_ACCENT, TAB_WIDTH,
                                   focused_terminal_input, submit_terminal_command, vga_text)
from context_menu_test import wait

NOTE = "TCP needs a trusted entropy source; boot with"


class TextScenario:
    def prepare(self, _disk, temp):
        self.vga = temp / "ipinfo-vga.bin"

    def qemu_args(self, _temp):
        return []

    def exercise(self, _shot, qmp, type_text, key):
        def raw():
            qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
            return self.vga.read_bytes()

        def screen():
            return vga_text(raw())

        def visible(text, timeout=30):
            try:
                wait(lambda: text in screen(), text, timeout)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err

        def command(line):
            wait(lambda: screen().rstrip().endswith("root@kos:/#"), "live root prompt", 20)
            type_text(line)
            key("ret")

        command("ipinfo example.org")
        visible("KOs ipinfo | example.org")
        visible("Q exits")
        cells = raw()
        rows = [cells[r * 160:(r + 1) * 160] for r in range(25)]
        text = [bytes(row[::2]).decode("ascii", "replace") for row in rows]
        # Title bar on blue, a section bar on cyan with its source, the warning
        # in yellow, the key bar on grey
        assert rows[0][1] == 0x1f, hex(rows[0][1])
        head = next(i for i, t in enumerate(text) if t.startswith(" Registration "))
        assert rows[head][3] == 0x30 and text[head].rstrip().endswith("WHOIS"), (text[head], hex(rows[head][3]))
        warn = next(i for i, t in enumerate(text) if NOTE in t)
        assert warn == head + 1 and rows[warn][text[warn].index(NOTE) * 2 + 1] == 0x0e, text[warn]
        assert rows[24][1] == 0x70 and "Q exits" in text[24], text[24]
        # Enter does not leave; Q does, and the report stays in the console
        key("ret")
        visible("Q exits", 5)
        key("q")
        wait(lambda: "KOs ipinfo |" not in screen(), "panel closed", 15)
        visible("ipinfo: example.org")
        visible("Registration (WHOIS): " + NOTE)
        command("clear")
        wait(lambda: "ipinfo:" not in screen(), "cleared console", 15)
        # Plain lines: no panel, straight back to the prompt
        command("ipinfo --text example.org")
        visible("Registration (WHOIS): " + NOTE)
        wait(lambda: screen().rstrip().endswith("root@kos:/#"), "prompt after --text", 20)
        assert "KOs ipinfo |" not in screen()


class GraphicalScenario:
    # Wait for the real focused prompt instead of submitting a startup Enter.
    skip_boot_enter = True

    def prepare(self, _disk, temp):
        self.temp = temp

    def qemu_args(self, _temp):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def focus():
            def prompt():
                frame = shot()
                w, _, rgb = frame
                at = rgb.find(TAB_ACCENT * (TAB_WIDTH - 1))
                if at < 0:
                    return None
                pos = (at // 3 % w, at // 3 // w)
                return pos if focused_terminal_input(frame, pos, 0, "") else None
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": 0}},
                {"type": "abs", "data": {"axis": "y", "value": 0}}])
            return wait(prompt, "focused terminal")

        def shown(text, colour):
            return glyph_text_origin(shot(), text, bytes.fromhex(colour), step_y=1)

        first = focus()
        submit_terminal_command(shot, type_text, key, first, 0, "ipinfo example.org")
        wait(lambda: shown("Q or Esc closes", "8aa0b8"), "ipinfo window", 40)
        wait(lambda: shown(NOTE, "facc15"), "the report in the window", 15)
        # Enter from the launching terminal may repeat here: it must not close the window
        key("ret")
        wait(lambda: shown("Q or Esc closes", "8aa0b8"), "window after Enter", 5)
        qmp("screendump", filename=str(self.temp / "ipinfo-window.ppm"))
        key("q")
        wait(lambda: not shown("Q or Esc closes", "8aa0b8"), "closed ipinfo window", 15)
        wait(lambda: focused_terminal_input(shot(), first, 0, ""), "restored terminal", 20)
        # The terminal (under the window until now) only says where the report went
        assert glyph_text_origin(shot(), "opens in its own window")
        assert not glyph_text_origin(shot(), NOTE)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    ap.add_argument("--disabled-profile", action="store_true")
    args = ap.parse_args()
    global NOTE
    if args.disabled_profile:
        NOTE = "not available in this build"
    iso, disk = args.iso.resolve(strict=True), args.disk.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="ipinfo-text-") as vm:
        run(iso, disk, False, Path(vm), scenario=TextScenario())
    print("ipinfo text console: PASS (kcurses panel, coloured sections, Q returns, --text plain)", flush=True)
    with tempfile.TemporaryDirectory(prefix="ipinfo-gui-") as vm:
        run(iso, disk, True, Path(vm), scenario=GraphicalScenario())
    print("ipinfo graphical desktop: PASS (own window, Enter kept, Q closes, terminal restored)", flush=True)


if __name__ == "__main__":
    main()
