#!/usr/bin/env python3
"""Real keyboard/framebuffer checks for scrollback in both KOs shell frontends."""
from pathlib import Path
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from qemu_accel import selected as selected_accel
from context_menu_test import picture, pixel, wait
import kos_keys
from ci_phase import begin, end, measured

BG = bytes.fromhex("0e131b")
FG = bytes.fromhex("cbd5e1")
SOURCE = Path(__file__).resolve().parents[1]
FONT = (SOURCE / "kernel/src/graphics/font8x8_basic.cpp").read_text()
GLYPHS = [
    tuple(int(b, 16) for b in re.findall(r"0x[0-9A-Fa-f]{2}", line))
    for line in re.findall(r"\{(?:0x[0-9A-Fa-f]{2},?){8}\}", FONT)
]


def glyph_text_origin(frame, content, fg=FG, step_y=2):
    width, height, rgb = frame
    glyphs = [GLYPHS[ord(char) - 32] for char in content]
    masks = [[bool(glyph[row] & (1 << bit))
              for glyph in glyphs for bit in range(8)] for row in range(8)]
    best = None
    for row, mask in enumerate(masks):
        run = 0
        for col, ink in enumerate(mask + [False]):
            if ink:
                run += 1
            elif run:
                if best is None or run > best[0]:
                    best = (run, row, col - run)
                run = 0
    if best is None:
        return None
    n, row, col = best
    stride = width * 3
    key = fg * n
    offset = rgb.find(key)
    while offset >= 0:
        origin = offset - row * step_y * stride - col * 3
        if origin >= 0 and origin % 3 == 0 and origin % stride + len(masks[0]) * 3 <= stride:
            x, y = (origin % stride) // 3, origin // stride
            if y + 8 * step_y <= height and all(
                    (rgb[origin + rr * step_y * stride + cc * 3:origin + rr * step_y * stride + cc * 3 + 3] == fg) == ink
                    for rr, mask in enumerate(masks) for cc, ink in enumerate(mask)
                ):
                return x, y
        offset = rgb.find(key, offset + 1)
    return None


def glyph_run_origin(frame, char):
    return glyph_text_origin(frame, char * 18)


TAB_ACCENT = bytes.fromhex("5eead4")
PROMPT_USER = bytes.fromhex("55ff55")
PROMPT_MARKER = bytes.fromhex("55ffff")
TAB_WIDTH = 116
ROOT_PROMPT = "root@kos:/# "


def focused_terminal_input(frame, first_tab, tab_index, value, prompt=ROOT_PROMPT, path_cols=()):
    """Match the selected terminal's *live* root prompt and exact input.

    The inverse 8x16 cursor block is painted only for a focused terminal
    outside a foreground panel. The historical prompt alone is not enough.
    The client border clips column zero, so ignore only that pixel column.
    """
    if any(not 32 <= ord(ch) < 127 for ch in value):
        raise ValueError("terminal input fixture must be printable ASCII")
    w, h, _ = frame
    x, y = first_tab
    tab_x = x + tab_index * TAB_WIDTH
    if not (tab_index in (0, 1) and x >= 1 and y >= 0
            and tab_x + TAB_WIDTH - 1 <= w and y + 2 < h):
        return False
    if not all(pixel(frame, tab_x + dx, y + dy) == TAB_ACCENT
               for dy in (0, 1) for dx in range(TAB_WIDTH - 1)):
        return False
    left = x - 1
    text = prompt + value
    cursor = left + len(text) * 8
    if len(text) >= 80 or cursor + 8 > w:
        return False

    def glyph_at(ch, color, col, gy):
        glyph = GLYPHS[ord(ch) - 32]
        gx = left + col * 8
        return all((pixel(frame, gx + b, gy + r) == color)
                   == bool(glyph[r // 2] & (1 << b))
                   for r in range(16) for b in range(1 if col == 0 else 0, 8))

    # The fixture creates an 80x25 terminal with the tall font. Old prompts
    # can still be above it; the exact cursor position identifies the live one.
    for gy in range(y + 2, min(y + 2 + 25 * 16, h - 15), 16):
        if not all(pixel(frame, cursor + dx, gy + dy) == FG
                   for dy in range(16) for dx in range(8)):
            continue
        if all(glyph_at(ch, PROMPT_USER if col < 4 else
                        PROMPT_MARKER if col == len(prompt)-2 else
                        bytes.fromhex("ffff55") if col in path_cols else FG, col, gy)
               for col, ch in enumerate(text)):
            return True
    return False


def submit_terminal_command(shot, type_text, key, first_tab, tab_index, value, prompt=ROOT_PROMPT, path_cols=()):
    """Prove readiness and echo each key before submitting; never retry a key."""
    wait(lambda: focused_terminal_input(shot(), first_tab, tab_index, "", prompt, path_cols),
         f"tab {tab_index + 1} focused shell prompt")
    for end, ch in enumerate(value, 1):
        type_text(ch)
        wait(lambda: focused_terminal_input(shot(), first_tab, tab_index, value[:end], prompt, path_cols),
             f"tab {tab_index + 1} command input {value[:end]!r}", 5)
    key("ret")



def vga_text(data):
    """Decode the visible 80x25 VGA text cells, ignoring their attributes."""
    if len(data) != 4000:
        raise RuntimeError("Incomplete VGA text screen")
    cells = data[::2]
    return "\n".join(cells[i:i+80].decode("ascii", "replace").rstrip()
                     for i in range(0, len(cells), 80))


def text_login(screen, type_text, key):
    """Log in once, only when the guest has acknowledged each input.

    Serial boot messages precede the usable VGA login prompt and can also
    interleave with other CPUs' logs. The actual login screen has a centered
    heading, mode label and blank separator followed by the editable row.
    Match that row and the following password/welcome rows, not stray boot
    text left below them. Password feedback is masked by the guest.
    """
    deadline = time.monotonic() + 25

    def expect(value, description, budget=25):
        def match():
            lines = screen().splitlines()
            headings = [i for i in range(len(lines)-2)
                        if lines[i].strip() == "KOs System - text console"
                        and lines[i+1].strip() in (
                            "Sign in to continue",
                            "LEGACY mode: only run trusted software (Ring 0)")
                        and not lines[i+2].strip()]
            if len(headings) != 1:
                return False
            row = headings[0] + 3
            if value.startswith("KOS login:"):
                return row < len(lines) and lines[row] == value.rstrip()
            if value.startswith("Password:"):
                return (row+1 < len(lines) and lines[row] == "KOS login: root"
                        and lines[row+1] == value.rstrip())
            return (row+4 < len(lines) and lines[row] == "KOS login: root"
                    and lines[row+1] == "Password: ****"
                    and lines[row+2] == "Welcome to KOS Shell"
                    and lines[row+3] in (
                        "PROTECTED: external programs run in Ring 3",
                        "LEGACY: only run trusted software (Ring 0)")
                    and lines[row+4] == value.rstrip())
        remaining = min(budget, deadline - time.monotonic())
        if remaining <= 0:
            raise RuntimeError(f"Timed out: {description}")
        wait(match, description, remaining)

    expect("KOS login:", "visible text login prompt")
    for end, char in enumerate("root", 1):
        type_text(char)
        expect("KOS login: " + "root"[:end], "text login username echo", 5)
    key("ret")
    expect("Password:", "visible text password prompt")
    for end, char in enumerate("root", 1):
        type_text(char)
        expect("Password: " + "*" * end, "text login masked password echo", 5)
    key("ret")
    expect(ROOT_PROMPT, "authenticated root prompt")


def authenticated_text_root_row(screen):
    """Return the root prompt row anchored to the just-completed login."""
    rows = screen.splitlines()
    expected = ("KOS login: root", "Password: ****", "Welcome to KOS Shell",
                "PROTECTED: external programs run in Ring 3", ROOT_PROMPT.rstrip())
    matches = [i + 7 for i in range(len(rows) - 7)
               if rows[i].strip() == "KOs System - text console"
               and rows[i+1].strip() == "Sign in to continue"
               and not rows[i+2].strip()
               and tuple(rows[i+3:i+8]) == expected]
    return matches[0] if len(matches) == 1 else None


class TextProcessSession:
    """Track the live text prompt through the process-test command flow.

    These fixtures start at the authenticated root prompt, stay in / and
    clear before each command. VGA cells below the current cursor may
    contain stale boot output; a trailing row is not a cursor position.
    """
    def __init__(self, screen, type_text, key):
        self.screen, self.type_text, self.key = screen, type_text, key
        self.prompt = ROOT_PROMPT
        self.row = None

        def ready():
            self.row = authenticated_text_root_row(self.screen())
            return self.row is not None
        wait(ready, "authenticated process-test root prompt")

    def _row_is(self, row, value):
        rows = self.screen().splitlines()
        return row < len(rows) and rows[row] == value.rstrip()

    def _submit(self, value):
        if not value or len(self.prompt + value) >= 80 or any(
                not 32 <= ord(ch) < 127 for ch in value):
            raise ValueError("process-test command must fit one VGA row")
        wait(lambda: self._row_is(self.row, self.prompt), "current text prompt")
        for end, ch in enumerate(value, 1):
            self.type_text(ch)
            wait(lambda: self._row_is(self.row, self.prompt + value[:end]),
                 f"text command input {value[:end]!r}", 5)
        self.key("ret")

    def switch_to_user(self):
        if self.prompt != ROOT_PROMPT:
            raise RuntimeError("expected root session before su")
        row = self.row
        expected = (ROOT_PROMPT + "su user", "Password:", "Login successful", "user@kos:/$")
        self._submit("su user")
        wait(lambda: tuple(self.screen().splitlines()[row:row+2]) == expected[:2],
             "hidden su password prompt")
        self.type_text("user")
        wait(lambda: self._row_is(row+1, "Password:"), "password remains hidden")
        self.key("ret")
        # Require the verified input and successful authentication immediately
        # before the new prompt. A historical user prompt is not sufficient.
        wait(lambda: tuple(self.screen().splitlines()[row:row+4]) == expected,
             "user session")
        self.row = row + 3
        self.prompt = "user@kos:/$ "

    def command(self, value, marker, seconds=30):
        self._submit("clear")

        def cleared():
            rows = self.screen().splitlines()
            return bool(rows) and rows[0] == self.prompt.rstrip() and not any(rows[1:])
        wait(cleared, "fresh text screen and restored prompt")
        self.row = 0
        self._submit(value)

        def output_ready():
            rows = self.screen().splitlines()
            return bool(rows) and rows[0] == self.prompt + value and any(
                marker in line for line in rows[1:])
        wait(output_ready, f"{value}: {marker}", seconds)

        def completed():
            rows = self.screen().splitlines()
            if not rows or rows[0] != self.prompt + value:
                return False
            matches = [i for i in range(1, len(rows))
                       if rows[i] == self.prompt.rstrip()
                       and any(marker in line for line in rows[1:i])]
            if len(matches) != 1:
                return False
            self.row = matches[0]
            return True
        wait(completed, f"{value}: returned text prompt", 20)


@measured("test", "shell-scrollback")
def run(iso, seed, graphical, temp, clock=False, tabs=False, trace_fd=None, trace_hops=None, trace_geo=None, demo=False, graphics_demos=False, scenario=None, top_panel=False, clear_shell=False, legacy=False):
    disk, serial, qmp, dump = (temp / n for n in ("scratch.img", "serial.log", "qmp.sock", "screen"))
    shutil.copyfile(seed, disk)
    output = temp / "scroll.txt"
    output.write_text(("A" * 36 + "\n") * 45 + ("Q" * 36 + "\n") * 240
                      + ("Y" * 36 + "\n") * 22 + ("Z" * 36 + "\n") * 22 + "X" * 36 + "\n")
    subprocess.run(["mcopy", "-o", "-i", str(disk), str(output), "::/home/examples/scroll.txt"], check=True)
    if clock:
        path = "::/usr/share/desktop/CLOCK.DES"
        installed = subprocess.check_output(["mtype", "-i", str(disk), path])
        assert b"Exec=/bin/date.elf" in installed and b"X-KOS-Autostart=false" in installed
        desktop = temp / "clock.desktop"
        desktop.write_bytes(installed.replace(b"X-KOS-Autostart=false", b"X-KOS-Autostart=true"))
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(desktop), path], check=True)
    elif graphical:
        desktop = temp / "scroll.des"
        desktop.write_text("[Desktop Entry]\nName=Scrollback test\nExec=builtin:terminal\nX-KOS-Autostart=true\n")
        subprocess.run(["mcopy", "-i", str(disk), str(desktop), "::/USR/SHARE/DESKTOP/"], check=True)

    if scenario:
        scenario.prepare(disk, temp)

    if trace_fd is not None:
        static = temp / "network.cfg"
        static.write_text("ifname=eth0\nmode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
                          "gateway=10.0.2.2\ndns=" +
                          getattr(scenario, "network_dns", "10.0.2.2") + "\n", encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(static), "::/etc/network.cfg"], check=True)
    network = (["-nic", "none"] if trace_fd is None else
               ["-netdev", f"socket,id=trace,fd={trace_fd}", "-device",
                "e1000,netdev=trace,mac=52:54:00:12:34:56"])

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    boot_label = "graphical-shell" if graphical else "text-shell"
    boot_start = begin("boot", boot_label)
    with subprocess.Popen([
        "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", os.environ.get("KOS_QEMU_CPUS", "2"),
        "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide,snapshot={'off' if getattr(scenario, 'persist_scratch', False) else 'on'}",
        "-display", getattr(scenario, "display", "none"), "-monitor", "none",
        "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off",
    ] + network + (scenario.qemu_args(temp) if scenario else []) + (["-rtc", "base=2024-02-29T13:14:00,clock=vm"] if clock else []),
        pass_fds=(trace_fd,) if trace_fd is not None else ()) as vm:
        try:
            wait(qmp.exists, "QMP socket")
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(8)
                sock.connect(str(qmp))
                with sock.makefile("rwb") as stream:
                    json.loads(stream.readline())

                    def q(method, **args):
                        stream.write(json.dumps({"execute": method, "arguments": args}).encode() + b"\n")
                        stream.flush()
                        while (line := stream.readline()):
                            reply = json.loads(line)
                            if "error" in reply:
                                raise RuntimeError(reply["error"])
                            if "return" in reply:
                                return reply["return"]
                        raise RuntimeError("QMP closed")

                    def key(*names):
                        q("send-key", keys=[{"type": "qcode", "data": name} for name in names],
                          **{"hold-time": 40})
                        time.sleep(0.13)

                    def type_text(value):
                        for c in value:
                            key(*kos_keys.keys(c))

                    def shot():
                        q("screendump", filename=str(dump))
                        return picture(dump)

                    def see(letter):
                        if graphical:
                            return glyph_run_origin(shot(), letter)
                        q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                        return (letter.encode() * 18) in dump.read_bytes()[::2]

                    q("qmp_capabilities")
                    if not graphical or legacy:
                        time.sleep(2.5)
                        entry = 3 if graphical else (4 if legacy else 2)
                        for k in ("down",) * entry + ("ret",):
                            key(k)
                    if not graphical:
                        def login_screen():
                            q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                            return vga_text(dump.read_bytes())
                        try:
                            text_login(login_screen, type_text, key)
                        except RuntimeError:
                            print("VGA at text login failure:\n" + login_screen(), flush=True)
                            raise
                    else:
                        wait(lambda: "BOOT STAGE: Complete" in log(), "graphical boot", 55)
                        for k in getattr(scenario, "graphical_login_keys", ("tab", *"root", "ret")):
                            key(k)
                        wait(lambda: log().count("Threaded shell created") >= 2, "visible terminal")
                        # The autostart and default shell are created before
                        # the desktop finishes switching focus after login.
                        time.sleep(1.1)
                        # Scenarios that verify the actual focused prompt do not
                        # need an extra Enter during shell startup. Sending it
                        # while ShowPrompt is drawing can split "root@kos:/# ".
                        if not getattr(scenario, "skip_boot_enter", False):
                            key("ret")
                        time.sleep(0.35)
                    execution_mode = "LEGACY" if legacy else "PROTECTED"
                    wait(lambda: f"Execution mode: {execution_mode}" in log(), f"{execution_mode} boot")
                    end("boot", boot_label, boot_start)
                    if clock:
                        # The window's left border clips the first pixel column.
                        wait(lambda: glyph_text_origin(shot(), "024-02-29 13:"), "protected Clock menu output", 18)
                        assert "protected mode: external launcher refused" not in log()
                        q("quit")
                        vm.wait(timeout=8)
                        print("Desktop Clock: PASS (installed launcher displays RTC date in protected mode)")
                        return
                    if top_panel:
                        def line(value):
                            type_text(value)
                            key("ret")
                            # Wait for the shell to leave its command worker,
                            # not merely for the previous output to be visible.
                            time.sleep(0.6)
                        def shown(value, fg=FG):
                            return glyph_text_origin(shot(), value, fg, 2)
                        line("echo beforetop")
                        wait(lambda: shown("eforetop"), "graphical history before top", 20)
                        line("top")
                        wait(lambda: shown("KOs top | Ring 3", bytes.fromhex("ffffff")), "graphical top panel", 20)
                        wait(lambda: shown("Sort: CPU"), "initial CPU sort", 15)
                        key("f6")
                        wait(lambda: shown("Sort: PID"), "graphical top keyboard remains scoped", 15)
                        key("f1")
                        wait(lambda: shown("Only processes owned by your UID"), "graphical monitor help", 15)
                        key("q")
                        wait(lambda: shown("eforetop") and not shown("KOs top | Ring 3", bytes.fromhex("ffffff")),
                             "graphical top exit restores previous terminal", 15)
                        line("echo aftertop")
                        wait(lambda: shown("ftertop"), "graphical terminal accepts command after top", 15)
                        q("quit")
                        vm.wait(timeout=8)
                        print("Ring 3 top panel: PASS (graphic display, sorting, help, clean return)")
                        return
                    if scenario:
                        scenario.exercise(shot, q, type_text, key)
                        q("quit")
                        vm.wait(timeout=8)
                        return
                    if graphics_demos:
                        from ring3_graphics_demos_test import exercise
                        exercise(shot, q, type_text, key)
                        q("quit")
                        vm.wait(timeout=8)
                        return
                    if tabs or demo or clear_shell:
                        accent = bytes.fromhex("5eead4")
                        def tab_origin():
                            w, h, rgb = shot()
                            offset = rgb.find(accent * 115)
                            return (offset // 3 % w, offset // 3 // w) if offset >= 0 else None

                        x, y = wait(tab_origin, "first terminal tab")
                        def click(cx, cy):
                            w, h, _ = shot()
                            q("input-send-event", events=[
                                {"type": "abs", "data": {"axis": "x", "value": round(cx * 32767 / (w - 1))}},
                                {"type": "abs", "data": {"axis": "y", "value": round(cy * 32767 / (h - 1))}}])
                            time.sleep(0.15)
                            for down in (True, False):
                                q("input-send-event", events=[
                                    {"type": "btn", "data": {"button": "left", "down": down}}])
                                time.sleep(0.18)
                            q("input-send-event", events=[
                                {"type": "abs", "data": {"axis": "x", "value": 0}},
                                {"type": "abs", "data": {"axis": "y", "value": 0}}])
                            time.sleep(0.18)

                        def command(line):
                            type_text(line)
                            key("ret")
                            time.sleep(0.35)

                        def text_visible(label):
                            return glyph_text_origin(shot(), label)

                        if clear_shell:
                            command("echo keepfirst")
                            wait(lambda: text_visible("keepfirst"), "first tab has previous output")
                            click(x + 126, y - 10)
                            wait(lambda: (pos := tab_origin()) and pos[0] == x + 116, "second tab selected")
                            for alias in ("clear", "cls"):
                                command("echo onlysecond")
                                wait(lambda: text_visible("onlysecond"), "second tab has previous output")
                                time.sleep(0.35)
                                command(alias)
                                wait(lambda: not text_visible("onlysecond"), f"{alias} clears this tab")
                                key("pgup")
                                assert not text_visible("onlysecond")
                            click(x + 15, y - 10)
                            wait(lambda: (pos := tab_origin()) and pos[0] == x, "first tab still accessible")
                            wait(lambda: text_visible("keepfirst"), "first tab output was not cleared")
                            command("echo stillready")
                            wait(lambda: text_visible("stillready"), "first tab stays usable")
                            q("quit")
                            vm.wait(timeout=8)
                            print("Protected graphical clear: PASS (clear/cls affect only the current tab)")
                            return

                        if demo:
                            def panel_visible(label):
                                return glyph_text_origin(shot(), label, FG, 2)

                            def submit(tab, line):
                                submit_terminal_command(shot, type_text, key, (x, y), tab, line)

                            def ready(tab):
                                return focused_terminal_input(shot(), (x, y), tab, "")

                            submit(0, "kcurses")
                            wait(lambda: panel_visible("Pulsa Q o Intro."), "first tab waiting")
                            click(x + 126, y - 10)
                            wait(lambda: (pos := tab_origin()) and pos[0] == x + 116, "second tab selected")
                            submit(1, "/bin/kcurses.uelf")
                            wait(lambda: panel_visible("Pulsa Q o Intro."), "second tab waiting")
                            key("q")
                            wait(lambda: text_visible("cursers: fin"), "second tab exits")
                            submit(1, "echo secondready")
                            wait(lambda: text_visible("secondready") and ready(1), "second tab prompt returned")
                            click(x + 15, y - 10)
                            wait(lambda: (pos := tab_origin()) and pos[0] == x, "first tab selected again")
                            wait(lambda: panel_visible("Pulsa Q o Intro."), "first tab panel still waiting")
                            assert not text_visible("cursers: fin")
                            key("q")
                            wait(lambda: text_visible("cursers: fin"), "first tab gets its own Q")
                            submit(0, "echo firstready")
                            wait(lambda: text_visible("firstready") and ready(0), "first tab prompt returned")
                            q("quit")
                            vm.wait(timeout=8)
                            print("Console demo: PASS (two terminal tabs; one Q stops only its own program)")
                            return

                        command("cd /home/examples")
                        command("pwd")
                        wait(lambda: text_visible("home/examples"), "first tab cwd")
                        command("echo firstonly")
                        wait(lambda: text_visible("firstonly"), "first tab output")
                        command("top -n 8 -d 10")
                        wait(lambda: text_visible("sample 1"), "first tab started top")
                        click(x + 126, y - 10)
                        wait(lambda: (pos := tab_origin()) and pos[0] == x + 116, "second tab selected")
                        command("echo secondonly")
                        wait(lambda: text_visible("secondonly"), "independent second shell runs")
                        assert not text_visible("firstonly")
                        command("cd /etc")
                        command("pwd")
                        wait(lambda: text_visible("/etc"), "second tab cwd")
                        assert not text_visible("home/examples")
                        click(x + 15, y - 10)
                        wait(lambda: (pos := tab_origin()) and pos[0] == x, "first tab selected again")
                        wait(lambda: text_visible("sample 8"), "background first tab finished top")
                        assert not text_visible("secondonly")
                        command("pwd")
                        wait(lambda: text_visible("home/examples"), "first tab kept its directory")
                        assert not text_visible("/etc")

                        click(x + 219, y - 10)
                        assert tab_origin() == (x, y)
                        click(x + 126, y - 10)
                        wait(lambda: (pos := tab_origin()) and pos[0] == x + 116, "closed slot can reopen")
                        command("echo clean")
                        wait(lambda: text_visible("clean"), "reopened shell accepts input")
                        assert not text_visible("secondonly")

                        # Sample an untouched point in the terminal margin,
                        # then minimize the window and sample its actual underlay.
                        xx, yy = x + 646, y + 34
                        front = pixel(shot(), xx, yy)
                        click(x + 604, y - 30)
                        wait(lambda: tab_origin() is None, "minimize translucent window")
                        under = pixel(shot(), xx, yy)
                        expected = bytes((t * 224 + b * 31 + 127) // 255 for t, b in zip(BG, under))
                        assert front == expected and front != under and front != BG, (front, under, expected)
                        q("quit")
                        vm.wait(timeout=8)
                        print("Terminal tabs: PASS (independent cwd, output, running jobs, close/reopen and alpha blend)")
                        return
                    if trace_fd is not None:
                        route = [(1, 1), (17, 1), (17, 2)]
                        # The privacy override keeps the map and UDP fallback,
                        # but must not send any geolocation queries.
                        type_text("traceroute --no-geo -m 2 route.test")
                        key("ret")
                        wait(lambda: trace_hops == route, "automatic UDP retry and two TTLs", 35)
                        wait(lambda: bytes.fromhex("2b3a50") * 100 in shot()[2], "world map land mask")
                        wait(lambda: glyph_text_origin(shot(), "reached in 2 hops", bytes.fromhex("4ade80"), 1),
                             "UDP port unreachable at destination marks success", 20)
                        assert trace_geo == [], trace_geo
                        type_text("/bin/traceroute.uelf -m 2 route.test")
                        key("ret")
                        wait(lambda: trace_hops == route + route, "second trace", 35)
                        wait(lambda: trace_geo == ["ES", "US"], "geo DNS for measured public hops", 22)
                        wait(lambda: bytes.fromhex("f59e0b") in shot()[2] and
                             glyph_text_origin(shot(), "AS64500", bytes.fromhex("e2e8f0"), 1),
                             "geographic route and ASN visible", 20)
                        q("quit")
                        vm.wait(timeout=8)
                        print("Ring 3 route map: PASS (DNS, UDP fallback, default geography and opt-out)")
                        return
                    type_text("cat /home/examples/scroll.txt")
                    key("ret")
                    wait(lambda: see("X"), "latest output visible")
                    if see("Q"):
                        raise RuntimeError("Old rows visible before scrolling")
                    key("pgup")
                    wait(lambda: see("Y") and not see("X"), "PageUp shows older output")
                    for _ in range(15):
                        key("pgup")
                    wait(lambda: see("Q") and not see("A"), "oldest retained page after ring wraps")
                    for _ in range(15):
                        key("pgdn")
                    wait(lambda: see("X"), "PageDown returns to latest output")
                    key("pgup")
                    wait(lambda: see("Y") and not see("X"), "history shown again")
                    key("x")
                    wait(lambda: see("X"), "typing returns to live screen")
                    if graphical:
                        frame = shot()
                        w, h, _ = frame
                        origin = glyph_run_origin(frame, "X")
                        if not origin:
                            raise RuntimeError("Could not locate current output for mouse checks")
                        x, y = origin
                        track = bytes.fromhex("1f2a38")
                        thumb = bytes.fromhex("9bafc7")
                        dragging = bytes.fromhex("cbdeef")

                        def find_bar():
                            f = shot()
                            # The marker's first matched glyph can be one cell
                            # into its repeated line. Search the right gutter.
                            best = []
                            center_x = None
                            for column in range(x + 610, min(w, x + 650)):
                                ys = [yy for yy in range(max(0, y - 405), min(h, y + 100))
                                      if pixel(f, column, yy) in (track, thumb, dragging)]
                                if len(ys) > len(best):
                                    center_x, best = column, ys
                            return (center_x + 2, best[0] - 6) if len(best) >= 160 else None

                        def move(mx, my):
                            q("input-send-event", events=[
                                {"type": "abs", "data": {"axis": "x", "value": round(mx * 32767 / (w - 1))}},
                                {"type": "abs", "data": {"axis": "y", "value": round(my * 32767 / (h - 1))}},
                            ])
                            time.sleep(0.16)

                        def press(down):
                            q("input-send-event", events=[
                                {"type": "btn", "data": {"button": "left", "down": down}}])
                            time.sleep(0.16)

                        def bar_pixel():
                            return pixel(shot(), track_x, top + 18)

                        def thumb_y():
                            f = shot()
                            ys = [yy for yy in range(top + 6, min(h, top + 408))
                                  if pixel(f, track_x, yy) == thumb]
                            return ys[len(ys) // 2] if ys else None

                        move(x + 360, y - 125)
                        wait(lambda: not find_bar(), "bar hidden away from the right edge")
                        move(x + 634, y - 135)
                        track_x, top = wait(find_bar, "hover reveals the scrollbar", 8)
                        ty = wait(thumb_y, "scrollbar thumb at the bottom")
                        move(track_x, ty)
                        press(True)
                        move(x + 380, top + 11)
                        wait(lambda: see("Q") and not see("X"), "drag to older output")
                        wait(lambda: pixel(shot(), track_x, top + 18) == dragging,
                             "drag remains captured outside the gutter")
                        press(False)
                        wait(lambda: bar_pixel() not in (track, thumb, dragging), "bar hides when dragging ends outside")
                        move(track_x - 8, top + 90)
                        ty = wait(thumb_y, "scrollbar thumb at the top")
                        move(track_x, ty)
                        press(True)
                        move(x + 390, top + 409)
                        press(False)
                        wait(lambda: see("X"), "drag back to latest output")
                        move(track_x - 8, top + 100)
                        wait(lambda: bar_pixel() == track, "track available for click")
                        move(track_x, top + 9)
                        press(True)
                        press(False)
                        wait(lambda: see("Q") and not see("X"), "click track seeks into history")
                        print("Scrollback bar: PASS (edge hover, hide, drag capture and track click)")
                    q("quit")
                    vm.wait(timeout=8)
        except Exception:
            if dump.is_file() and os.environ.get("KOS_TEST_DUMP"):
                shutil.copyfile(dump, os.environ["KOS_TEST_DUMP"])
            print(log()[-9000:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)
    print("Scrollback: PASS (" + ("graphical pixels" if graphical else "VGA text bytes") + ")")


if __name__ == "__main__":
    modes = ("--clock", "--tabs", "--route-map", "--console-demo", "--top-panel", "--clear-shell")
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] not in modes):
        raise SystemExit("usage: shell_scrollback_test.py <iso> <seed> [--clock|--tabs|--route-map|--console-demo|--top-panel|--clear-shell]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    if sys.argv[3:] == ["--route-map"]:
        from ring3_trace_fixture import trace_fixture
        geo = []
        with tempfile.TemporaryDirectory(prefix="kos-route-map-") as work, trace_fixture(nat=True, geo_queries=geo) as (fd, hops):
            run(iso, seed, True, Path(work), trace_fd=fd, trace_hops=hops, trace_geo=geo)
        raise SystemExit(0)
    clock = sys.argv[3:] == ["--clock"]
    tabs = sys.argv[3:] == ["--tabs"]
    demo = sys.argv[3:] == ["--console-demo"]
    clear_shell = sys.argv[3:] == ["--clear-shell"]
    top_panel = sys.argv[3:] == ["--top-panel"]
    for graphical in ((True,) if clock or tabs or demo or top_panel or clear_shell else (False, True)):
        with tempfile.TemporaryDirectory(prefix="kos-terminal-") as work:
            run(iso, seed, graphical, Path(work), clock=clock, tabs=tabs, demo=demo, top_panel=top_panel, clear_shell=clear_shell)
