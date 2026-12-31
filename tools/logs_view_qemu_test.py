#!/usr/bin/env python3
"""logs: the system log in a kcurses panel or its own window (kernel/docs/logs.md).

Boots the normal image twice with no network card. The disk gets a known
/var/log/system.old (two boots, an error, a warning); system.log is what the
journal writes during this boot.
- Text console: logs opens a kcurses panel on system.log (title, filters,
  key bar); F finds a line as it is typed; O switches to system.old; E keeps
  only the errors; Tab shows the summary of types; Q gives the console back.
  logs --summary and logs --text print plain lines and open no panel.
- Graphical desktop: logs opens its own window, not in the terminal; finding,
  the errors chip and the summary work there too; Enter (still held from
  launching it) does not close it, Q does, and the terminal takes commands
  again.
Entries and filters themselves: tools/tests/logs_view_test.c.

usage: logs_view_qemu_test.py ISO DISK.img
"""
from pathlib import Path
import argparse
import subprocess
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from shell_scrollback_test import (run, glyph_text_origin, TAB_ACCENT, TAB_WIDTH,
                                   focused_terminal_input, submit_terminal_command, vga_text, TextProcessSession)
from context_menu_test import wait

OLD_LOG = (
    "--- KOs boot 2026-12-30 09:00:00 (RTC) ---\n"
    "[     0.100] Starting service: JOURNAL\n"
    "[     0.200] vfat-write: FAIL\n"
    "--- KOs boot 2026-12-30 10:00:00 (RTC) ---\n"
    "[     0.300] WINMAN: no mouse IRQ packets yet; polling fallback active\n"
    "[     0.400] NetworkManager: DHCP lease from: 10.0.2.2\n"
)


def seed_old_log(disk, temp):
    old = temp / "system.old"
    old.write_text(OLD_LOG, encoding="ascii")
    for folder in ("::/var", "::/var/log"):
        subprocess.run(["mmd", "-i", str(disk), folder], check=False, capture_output=True)
    subprocess.run(["mcopy", "-o", "-i", str(disk), str(old), "::/var/log/system.old"], check=True)


class TextScenario:
    def prepare(self, disk, temp):
        self.vga = temp / "logs-vga.bin"
        seed_old_log(disk, temp)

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

        session = TextProcessSession(screen, type_text, key)
        command("logs")
        visible("KOs logs | /var/log/system.log")
        visible("Q quit")
        cells = raw()
        rows = [cells[r * 160:(r + 1) * 160] for r in range(25)]
        text = [bytes(row[::2]).decode("ascii", "replace") for row in rows]
        assert rows[0][1] == 0x1f and rows[1][1] == 0x70 and rows[24][1] == 0x70, text[:2]
        assert "Level All" in text[1] and "Type All" in text[1], text[1]
        # Find this boot's journal line as it is typed
        key("f")
        type_text("journalservice")
        visible("Find journalservice_")
        visible("JournalService started")
        key("ret")
        visible("Find journalservice")
        # The rotated file: errors only, then the summary of types
        key("c")
        key("o")
        visible("KOs logs | /var/log/system.old")
        visible("=== boot 2 2026-12-30 10:00:00 ===")
        key("e")
        visible("Level Errors")
        visible("vfat-write: FAIL")
        assert "WINMAN" not in screen()
        cells = raw()
        line = next(r for r in range(25) if "vfat-write: FAIL" in vga_text(cells).splitlines()[r])
        row = cells[line * 160:(line + 1) * 160]
        assert row[12 * 2 + 1] & 0x0f == 0x0c, hex(row[12 * 2 + 1])   # ERROR in red
        key("tab")
        visible("All types")
        visible("Summary")
        key("tab")
        # Enter does not leave; Q does
        key("ret")
        visible("Q quit", 5)
        key("q")
        wait(lambda: "KOs logs |" not in screen(), "panel closed", 15)
        command("clear")
        # Plain text: the summary and filtered lines, no panel
        command("logs --summary --old")
        visible("/var/log/system.old: 6 entries, 2 boots")
        visible("Files")
        wait(lambda: screen().rstrip().endswith("root@kos:/#"), "prompt after --summary", 20)
        command("logs --text -l warn --old")
        visible("WARN  Desktop  WINMAN: no mouse IRQ packets yet")
        visible("ERROR Files    vfat-write: FAIL")
        wait(lambda: screen().rstrip().endswith("root@kos:/#"), "prompt after --text", 20)
        assert "KOs logs |" not in screen()
        assert "DHCP lease" not in screen()
        # The exact path, as the desktop's System Logs entry launches it
        command("clear")
        command("/bin/logs.uelf --summary --old")
        visible("/var/log/system.old: 6 entries, 2 boots")
        wait(lambda: screen().rstrip().endswith("root@kos:/#"), "prompt after the path", 20)
        command("clear")
        command("logs --summary --old -t files -g FAIL -l error")
        visible("/var/log/system.old: 1 entries, 2 boots")
        wait(lambda: screen().rstrip().endswith("root@kos:/#"), "filtered summary prompt", 20)
        allrow = next(row for row in screen().splitlines() if row.strip().startswith("All "))
        assert allrow.split() == ["All", "1", "0", "0", "1"], screen()
        # The grant is only for root and a verified executable.
        command("clear")
        wait(lambda: screen().splitlines()[0] == "root@kos:/#" and
             not any(screen().splitlines()[1:]), "fresh root prompt", 20)
        session.row = 0
        session.switch_to_user()
        for line in ("logs --text --old", "/bin/logs.uelf --summary --old", "logs --text"):
            session.command(line, "the system log is for root")
            assert "vfat-write: FAIL" not in screen() and "DHCP lease" not in screen()



class GraphicalScenario:
    # Wait for the real focused prompt instead of submitting a startup Enter.
    skip_boot_enter = True

    def prepare(self, disk, temp):
        self.temp = temp
        seed_old_log(disk, temp)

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
        submit_terminal_command(shot, type_text, key, first, 0, "logs")
        wait(lambda: shown("Q or Esc closes", "8aa0b8"), "logs window", 40)
        wait(lambda: shown("/var/log/system.log", "8aa0b8"), "the file in the header", 15)
        # Enter from the launching terminal may repeat here: it must not close the window
        key("ret")
        wait(lambda: shown("Q or Esc closes", "8aa0b8"), "window after Enter", 5)
        # Find this boot's journal line: the detail strip shows it in full
        key("f")
        type_text("journalservice")
        key("ret")
        wait(lambda: shown("Boot 1", "8aa0b8"), "the entry chosen", 15)
        # The rotated file, errors only (the chip), then the summary
        key("c")
        key("o")
        wait(lambda: shown("/var/log/system.old", "8aa0b8"), "system.old in the header", 15)
        key("e")
        wait(lambda: shown("vfat-write: FAIL", "f8fafc"), "the error, chosen", 15)
        assert not shown("WINMAN", "dbe4ee")
        qmp("screendump", filename=str(self.temp / "logs-window.ppm"))
        key("tab")
        wait(lambda: shown("All types", "7dd3fc"), "the summary", 15)
        key("q")
        wait(lambda: not shown("Q or Esc closes", "8aa0b8"), "closed logs window", 15)
        wait(lambda: focused_terminal_input(shot(), first, 0, ""), "restored terminal", 20)
        # Reopen, exercise an immediate key and cancel. Even if the first
        # resize and key arrive together, the viewer must return cleanly.
        submit_terminal_command(shot, type_text, key, first, 0, "logs --old")
        key("l")
        wait(lambda: shown("Q or Esc closes", "8aa0b8"), "reopened viewer", 20)
        key("ctrl", "c")
        wait(lambda: not shown("Q or Esc closes", "8aa0b8"), "cancelled viewer", 15)
        wait(lambda: focused_terminal_input(shot(), first, 0, ""), "restored terminal after cancel", 20)
        submit_terminal_command(shot, type_text, key, first, 0, "logs --text --old -t files")
        wait(lambda: focused_terminal_input(shot(), first, 0, ""), "plain graphical command completed", 25)
        assert not shown("Q or Esc closes", "8aa0b8")
        # System Logs is an explicit interactive desktop launch, not an
        # arbitrary background/captured invocation.
        w, h, _ = shot()
        qmp("input-send-event", events=[
            {"type": "abs", "data": {"axis": "x", "value": round(38 * 32767 / (w - 1))}},
            {"type": "abs", "data": {"axis": "y", "value": round((h - 11) * 32767 / (h - 1))}}])
        time.sleep(0.15)
        for down in (True, False):
            qmp("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
            time.sleep(0.15)
        time.sleep(1.0)
        type_text("system logs")
        key("ret")
        wait(lambda: shown("Q or Esc closes", "8aa0b8"), "System Logs desktop launcher", 30)
        key("q")
        wait(lambda: not shown("Q or Esc closes", "8aa0b8"), "desktop-launched viewer closed", 15)



def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("iso", type=Path)
    ap.add_argument("disk", type=Path)
    ap.add_argument("--only", choices=("text", "gui"))
    args = ap.parse_args()
    iso, disk = args.iso.resolve(strict=True), args.disk.resolve(strict=True)
    if args.only != "gui":
        with tempfile.TemporaryDirectory(prefix="logs-text-") as vm:
            run(iso, disk, False, Path(vm), scenario=TextScenario())
        print("logs text console: PASS (kcurses panel, find, system.old, errors, summary, plain text)", flush=True)
    if args.only != "text":
        with tempfile.TemporaryDirectory(prefix="logs-gui-") as vm:
            run(iso, disk, True, Path(vm), scenario=GraphicalScenario())
        print("logs graphical desktop: PASS (own window, find, system.old, errors, summary, Q closes)", flush=True)


if __name__ == "__main__":
    main()
