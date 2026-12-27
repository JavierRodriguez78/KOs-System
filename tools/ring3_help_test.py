#!/usr/bin/env python3
"""Verify the bundled help catalog and real keyboard navigation on both consoles."""
import json
import os
from pathlib import Path
import re
import sys
import subprocess
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from shell_scrollback_test import FG, glyph_text_origin, run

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


class Probe:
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

        def command(text):
            type_text(text)
            key("ret")
            # A matching echo line alone does not mean the prior shell job
            # has released foreground keyboard input.
            time.sleep(0.65)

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
        detail("help yield", "Instalado /bin (Ring 3)")
        wait(lambda: regular("yield | /bin/yield.uelf"), "both yield entry points documented")
        detail("/bin/help.uelf --list", "ield - Instalado /bin (Ring 3)")
        command("help nonexistent")
        wait(lambda: regular("comando no incluido"), "unknown command error")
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
        if self.mode == "missing":
            subprocess.run(["mdel", "-i", str(disk), target], check=True)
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
        elif self.mode == "rights":
            command("help portcheck", "Estado: Instalado /bin (Ring 3)")
            create_account(lambda line: (type_text(line), key("ret")), screen, 'helpcheck', 'labpass')
            switch_account(lambda line:(type_text(line),key("ret")),screen,"helpcheck","labpass")
            wait(lambda: "helpcheck@kos:" in screen(), "standard authenticated user", 20)
            time.sleep(0.5)
            type_text("help portcheck")
            key("ret")
            wait(lambda: "Estado: Requiere root" in screen(), "non-root sees denied root route", 20)
        elif self.mode == "other-files":
            command("help kcurses", "Estado: No instalado o ilegible")
            command("/bin/help.uelf kcurses_demo", "Estado: No instalado o ilegible")
            command("help kcursers_demo", "Estado: No instalado o ilegible")
            command("help browser", "Estado: Binario no coincide")
            command("help traceroute", "Estado: Instalado /bin (Ring 3)")
            command("help sshd", "Estado: No implementado (aviso)")
            command("help kcc", "Estado: Bloqueado en protegido")
        else:
            command("help", "install matching /bin/help.uelf")
            command("/bin/help.uelf --list", "install matching /bin/help.uelf")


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
