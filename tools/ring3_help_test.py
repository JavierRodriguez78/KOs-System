#!/usr/bin/env python3
"""Verify the bundled help catalog and real keyboard navigation on both consoles."""
import json
import os
from pathlib import Path
import re
import sys
import subprocess
import struct
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from shell_scrollback_test import (FG, ROOT_PROMPT, GLYPHS, glyph_text_origin, run,
    focused_terminal_input, submit_terminal_command)
from bin_audit import ORIGINAL, expected_help

ROOT = Path(__file__).resolve().parents[1]


def verify_catalog():
    path = ROOT / "kernel/user/help_catalog.inc"
    pattern = re.compile(r"KOS_HELP_ENTRY\((.*), ([A-Z_]+)\)")
    rows, routes = [], {}
    for line in path.read_text().splitlines():
        if line.startswith("/*") or not line.strip():
            continue
        match = pattern.fullmatch(line)
        if not match:
            raise RuntimeError(f"Invalid help catalog row: {line}")
        row = json.loads("[" + match.group(1) + "]")
        rows.append(row)
        routes[row[0]] = match.group(2)
    names = [row[0] for row in rows]
    if names != sorted(set(names)) or len(names) < 80:
        raise RuntimeError("The help catalog must have distinct, sorted command names")
    for row in rows:
        if len(row) != 6 or not all(x.strip() for x in row) or any(not x.isascii() for x in row):
            raise RuntimeError(f"Missing or non-displayable catalog fields: {row}")
        example = row[5].split()[0]
        if row[4].split()[0] != row[0] or (example != row[0] and
                not (row[0] == "./archivo.uelf" and example.startswith("./") and example.endswith(".uelf"))):
            raise RuntimeError(f"Wrong command in usage or example: {row}")
    commands = set()
    for filename in ("shell.cpp", "threaded_shell.cpp"):
        source = (ROOT / "kernel/src/console" / filename).read_text()
        commands.update(re.findall(r'(?:command|prog)(?:,\s*(?:\(const int8_t\*\))?"|\s*==\s*")([\w.-]+)"', source))
    registry = (ROOT / "kernel/src/console/registry.cpp").read_text()
    commands.update(re.findall(r'Register\(\(const int8_t\*\)"([\w.-]+)"', registry))
    sysapi = (ROOT / "kernel/src/lib/sysapi.cpp").read_text()
    commands.update(re.findall(r'\{"([\w.-]+)", kos_\w+_user_begin', sysapi))
    from system_bin import load_manifest
    manifest = load_manifest()
    installed = {value for entry in manifest.values()
                 for value in (entry.name, entry.alias, entry.alias2) if value}
    bundled = set(re.findall(r'"([a-z0-9_-]+)"',
                       sysapi.split("kBundledApplets[] = {", 1)[1].split("};", 1)[0]))
    media = set(re.findall(r'\{"([\w.-]+)", kos_\w+_user_begin', sysapi))
    assert installed <= set(names)
    assert all(name in installed | bundled | media for name, route in routes.items() if route == "AUTO")
    assert routes["sshd"] == "STUB" and routes["kcc"] == "LEGACY"
    assert routes["cd"] == "SHELL_BOTH" and routes["cpuadapt"] == "AUTO"
    assert routes["adduser"] == "SHELL_BOTH"
    missing = commands.difference(names)
    if missing:
        raise RuntimeError(f"Commands from the shell or registry lack help: {sorted(missing)}")
    print(f"Help catalog: PASS ({len(rows)} command sheets)", flush=True)


def audit_catalog_pages(screen, shot, key, graphical=False, first_tab=None, disabled=False):
    """Check every actual status, including exact alias spellings and exceptions.

    On the desktop compare complete glyph cells, including the first character
    (its first pixel alone is clipped by the terminal border). A suffix-only
    match could mistake ls for ps. Pages overlap by one row.
    """
    states = expected_help(graphical, disabled)
    expected = {f"{name} - {state}" for name, state in states.items()}
    seen = set()
    if graphical:
        left, top = first_tab[0]-1, first_tab[1]+2
        # Compare foreground masks against the rendered cells without relying
        # on the precise composited background color.
        masks = {line: tuple(bytes(bool(GLYPHS[ord(ch)-32][ry//2] & (1 << bit))
                                   for ch in line for bit in range(8))
                             for ry in range(16)) for line in expected}
        def page():
            width, height, rgb = shot()
            result = set()
            for row in range(25):
                y = top + row*16
                if y+16 > height:
                    break
                # Predecode foreground flags once per row of the screenshot.
                pixels = []
                for r in range(16):
                    pos = (width*(y+r)+left)*3
                    data = rgb[pos:pos+80*8*3]
                    pixels.append(bytes(data[i:i+3] == FG for i in range(0,len(data),3)))
                for line, mask in masks.items():
                    n = len(mask[0])
                    # Check a meaningful raster row first, then all rows.
                    if pixels[4][1:n] != mask[4][1:] or pixels[10][1:n] != mask[10][1:]:
                        continue
                    if all(pixels[r][1:n] == mask[r][1:] and not any(pixels[r][n:n+8])
                           for r in range(16)):
                        result.add(line)
            return result
        ready = lambda: focused_terminal_input(shot(), first_tab, 0, "")
    else:
        def page():
            return expected.intersection(screen().splitlines())
        ready = lambda: ROOT_PROMPT.rstrip() in screen().splitlines()

    wait(ready, "live prompt after full help catalog", 25)
    current = page()
    if not current:
        raise RuntimeError("empty rendered catalog page")
    seen.update(current)
    pages = 0
    while seen != expected and pages < 8:
        previous = current
        key("pgup")
        current = wait(lambda: (result if (result := page()) and result != previous else None),
                       "previous catalog page", 15)
        seen.update(current)
        pages += 1
    if seen != expected:
        raise RuntimeError(f"catalog mismatches: {sorted(expected-seen)}")
    for _ in range(pages):
        key("pgdn")
    wait(ready, "returned to live catalog prompt", 25)
    for name in sorted(ORIGINAL):
        print(f"BIN HELP {name}: {states[name]} PASS")
    print(f"BIN HELP AUDIT PASS: {len(seen)} exact rows, "
          f"{'GUI' if graphical else 'text'}, {'disabled' if disabled else 'normal'}, "
          f"{os.environ.get('KOS_QEMU_CPUS','2')} vCPU", flush=True)


class Probe:
    skip_boot_enter = True

    def __init__(self, graphical):
        self.graphical = graphical

    def prepare(self, _disk, root):
        self.vga = root / "help.bin"

    def qemu_args(self, _root):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        if self.graphical:
            def active_tab():
                width, _, pixels = shot()
                offset = pixels.find(bytes.fromhex("5eead4") * 115)
                return (offset // 3 % width, offset // 3 // width) if offset >= 0 and offset % 3 == 0 else None
            first_tab = wait(active_tab, "active terminal tab")

        def command(text):
            if self.graphical:
                submit_terminal_command(shot, type_text, key, first_tab, 0, text)
                return
            # Require a fresh, empty prompt and each acknowledged character.
            # Waiting for the previous output alone accepts a still-busy shell.
            def ready():
                rows = screen().splitlines()
                matches = [i for i, row in enumerate(rows) if row == ROOT_PROMPT.rstrip()]
                return (matches[-1],) if matches else None
            row = wait(ready, "live text prompt")[0]
            for end, ch in enumerate(text, 1):
                type_text(ch)
                wait(lambda: screen().splitlines()[row] == (ROOT_PROMPT + text[:end]).rstrip(),
                     f"text command input {text[:end]!r}", 8)
            key("ret")

        def panel(text, fg=FG):
            if self.graphical:
                return glyph_text_origin(shot(), text, fg, 2)
            return text in screen()

        def regular(text):
            return glyph_text_origin(shot(), text, FG) if self.graphical else text in screen()

        if not self.graphical:
            wait(lambda: regular("root@kos:"), "text prompt")
        command("echo beforehelp")
        wait(lambda: regular("beforehelp"), "shell content before help")
        command("help")
        try:
            wait(lambda: panel("KOs Help | Ring 3", bytes.fromhex("ffffff")), "help title")
        except RuntimeError as err:
            if self.graphical:
                location = Path(os.environ.get("KOS_HELP_TEST_DIAGNOSTICS", "/tmp")) / "help-failed.ppm"
                qmp("screendump", filename=str(location))
                raise RuntimeError(f"Help did not draw its title; screenshot: {location}") from err
            raise RuntimeError(screen()) from err
        key("pgdn")
        key("home")
        type_text("/")
        type_text("traceroute")
        key("ret")
        wait(lambda: panel("Comandos: 1"), "filter selects traceroute")
        key("ret")
        wait(lambda: panel("traceroute --no-geo 10.0.2.2"), "traceroute example")
        key("esc")
        wait(lambda: panel("Comandos: 1"), "escape returns to filtered catalog")
        key("esc")
        type_text("/")
        type_text("nonexistent")
        key("ret")
        wait(lambda: panel("No hay coincidencias.", bytes.fromhex("55ffff")) if self.graphical
             else panel("No hay coincidencias."), "unknown filter shows empty state")
        key("q")
        wait(lambda: regular("beforehelp") and not panel("KOs Help | Ring 3", bytes.fromhex("ffffff")),
             "previous screen restored")
        # Hiding the panel precedes the shell clearing its foreground flag.
        time.sleep(0.65)
        command("help top")
        try:
            wait(lambda: regular("top -n 2"), "text detail, without a panel")
        except RuntimeError as err:
            if self.graphical:
                location = Path(os.environ.get("KOS_HELP_TEST_DIAGNOSTICS", "/tmp")) / "help-detail-failed.ppm"
                qmp("screendump", filename=str(location))
                raise RuntimeError(f"Help did not print the text detail; screenshot: {location}") from err
            raise RuntimeError(screen()) from err
        # The graphical terminal clips the first column by one pixel.
        # Match the state value, not its left-aligned label, on a fresh page.
        def detail(line, marker):
            command("clear")
            wait(lambda: not regular(marker), "cleared previous help output")
            command(line)
            wait(lambda: regular(marker), line + " shows " + marker, 25)
        detail("/bin/help.uelf top", "Integrado Ring 3")
        detail("help sshd", "No implementado (aviso)")
        detail("help kcursers_demo", "Alias /bin (Ring 3)")
        detail("help cd", "Interno de consola")
        detail("help cpustat", "Instalado /bin (Ring 3)")
        detail("help ls", "Instalado /bin (Ring 3)")
        detail("help dir", "Alias /bin (Ring 3)")
        detail("help cls", "Alias interno de consola")
        detail("help neofetch", "Alias interno de consola")
        detail("help hello", "Interno de consola")
        detail("help yield", "Instalado /bin (Ring 3)")
        wait(lambda: regular("yield | /bin/yield.uelf"), "both yield entry points documented")
        detail("/bin/help.uelf --list", "ield - Instalado /bin (Ring 3)")
        audit_catalog_pages(screen, shot, key, self.graphical, first_tab if self.graphical else None)
        command("help nonexistent")
        wait(lambda: regular("comando no incluido"), "unknown command error")
        # Canonical names and aliases execute the same command in both consoles.
        usage = "sage: ls" if self.graphical else "Usage: ls"  # left edge clips the U
        detail("ls -h", usage)
        detail("dir -h", usage)
        detail("/bin/ls.uelf -h", usage)
        detail("hello", "KOs System i386")
        detail("neofetch", "KOs System i386")
        command("echo afterhelp")
        wait(lambda: regular("afterhelp"), "console still accepts input")


class StatusProbe:
    """Disposable seed modifications prove the catalog and loader fail closed."""
    def __init__(self, mode):
        self.mode = mode

    def prepare(self, disk, root):
        self.vga = root / "status.bin"
        target = "::/bin/help.uelf"
        if self.mode in ("rights", "disabled"):
            if self.mode == "disabled":
                assert subprocess.run(["mdir", "-i", str(disk), "::/bin/portcheck.uelf"],
                                      capture_output=True).returncode != 0
            return
        if self.mode == "other-files":
            subprocess.run(["mdel", "-i", str(disk), "::/bin/kcurses.uelf"], check=True)
            target = "::/bin/browser.uelf"
            # A private copy of the exact listing code, marked as a user
            # build, must not inherit the installed root read capability.
            private = root / "ls.uelf"
            binary = bytearray(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/ls.uelf"]))
            struct.pack_into("<I", binary, 36, 0x4B4F5301)
            private.write_bytes(binary)
            for folder in ("::/home/users", "::/home/users/0"):
                if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                    subprocess.run(["mmd", "-i", str(disk), folder], check=True)
            subprocess.run(["mcopy", "-i", str(disk), str(private), "::/home/users/0/ls.uelf"], check=True)
            foreign = root / "foreign-ls.uelf"
            foreign.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/yield.uelf"]))
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(foreign), "::/bin/ls.uelf"], check=True)
        if self.mode == "missing":
            subprocess.run(["mdel", "-i", str(disk), target], check=True)
            subprocess.run(["mdel", "-i", str(disk), "::/bin/ls.uelf"], check=True)
        else:
            foreign = root / "foreign.uelf"
            foreign.write_bytes(subprocess.check_output(
                ["mtype", "-i", str(disk), "::/bin/traceroute.uelf"]))
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(foreign), target], check=True)

    def qemu_args(self, _root):
        return []

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line, marker):
            type_text("clear")
            key("ret")
            wait(lambda: screen().rstrip().endswith("root@kos:/#") and marker not in screen(),
                 "fresh shell screen", 20)
            type_text(line)
            key("ret")
            try:
                wait(lambda: marker in screen() and screen().rstrip().endswith("root@kos:/#"),
                     marker, 20)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
            assert "KOs Help | Ring 3" not in screen()

        if self.mode == "disabled":
            command("help portcheck", "Estado: Deshabilitado en esta imagen")
            command("/bin/help.uelf browser", "Estado: Instalado /bin (Ring 3)")
            command("help --list", "yield - Instalado /bin (Ring 3)")
            audit_catalog_pages(screen, _shot, key, disabled=True)
        elif self.mode == "rights":
            command("help portcheck", "Estado: Instalado /bin (Ring 3)")
            command("help logs", "Estado: Instalado /bin (Ring 3)")
            create_account(lambda line: (type_text(line), key("ret")), screen, 'helpcheck', 'labpass')
            switch_account(lambda line:(type_text(line),key("ret")),screen,"helpcheck","labpass")
            wait(lambda: "helpcheck@kos:" in screen(), "standard authenticated user", 20)
            time.sleep(0.5)
            # Clear before each command: a previous root-only status is not
            # evidence that the newly requested entry has the same state.
            for line, name in (("help portcheck", "portcheck"), ("help logs", "logs"),
                               ("/bin/help.uelf logs", "logs")):
                type_text("clear")
                key("ret")
                def fresh():
                    rows = screen().splitlines()
                    return bool(rows and re.fullmatch(r"helpcheck@kos:.*\$", rows[0])
                                and not any(row.strip() for row in rows[1:]))
                wait(fresh, "fresh non-root prompt", 20)
                type_text(line)
                key("ret")
                def denied():
                    rows = screen().splitlines()
                    return (any(row.startswith(name + " [") for row in rows)
                            and "Estado: Requiere root" in rows
                            and re.fullmatch(r"helpcheck@kos:.*\$", screen().rstrip().splitlines()[-1]))
                wait(denied, f"non-root help {name} via {line}", 20)
        elif self.mode == "other-files":
            command("help kcurses", "Estado: No instalado o ilegible")
            command("/bin/help.uelf kcurses_demo", "Estado: No instalado o ilegible")
            command("help kcursers_demo", "Estado: No instalado o ilegible")
            command("help browser", "Estado: Binario no coincide")
            command("help ls", "Estado: Binario no coincide")
            command("help dir", "Estado: Binario no coincide")
            for name in ("ls", "dir", "/bin/ls.uelf"):
                command(name, "install matching /bin/ls.uelf")
            command("/home/users/0/ls.uelf /etc", "ls: access denied: /etc")
            command("/bin/dir.uelf", "choose a .uelf output under /home/users/")
            command("help traceroute", "Estado: Instalado /bin (Ring 3)")
            command("help sshd", "Estado: No implementado (aviso)")
            command("help kcc", "Estado: Bloqueado en protegido")
        else:
            command("help", "install matching /bin/help.uelf")
            command("/bin/help.uelf --list", "install matching /bin/help.uelf")
            if self.mode == "missing":
                for name in ("ls", "dir", "/bin/ls.uelf"):
                    command(name, "install matching /bin/ls.uelf")


if __name__ == "__main__":
    verify_catalog()
    if sys.argv[1:] == ["--catalog-only"]:
        raise SystemExit(0)
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    if sys.argv[3:] in (["--disabled-profile"], ["--rights"]):
        mode = "disabled" if sys.argv[3:] == ["--disabled-profile"] else "rights"
        for cpus in (1, 4):
            os.environ["KOS_QEMU_CPUS"] = str(cpus)
            with tempfile.TemporaryDirectory(prefix="kos-help-profile-") as work:
                run(iso, seed, False, Path(work), scenario=StatusProbe(mode))
            print(f"Help {mode} profile: PASS ({cpus} vCPU)", flush=True)
        raise SystemExit(0)
    if sys.argv[3:]:
        raise SystemExit("unknown help test mode")
    image = subprocess.check_output(["mtype", "-i", str(seed), "::/bin/help.uelf"])
    assert image[:7] == b"\x7fELF\x01\x01\x01"
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        for graphical in (False, True):
            with tempfile.TemporaryDirectory(prefix="kos-help-") as work:
                run(iso, seed, graphical, Path(work), scenario=Probe(graphical))
        for mode in ("other-files", "missing", "foreign", "rights"):
            with tempfile.TemporaryDirectory(prefix="kos-help-status-") as work:
                run(iso, seed, False, Path(work), scenario=StatusProbe(mode))
        print(f"Ring 3 help: PASS ({cpus} vCPU, text and graphical terminal)", flush=True)
