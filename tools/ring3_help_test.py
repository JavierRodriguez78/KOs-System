#!/usr/bin/env python3
"""Verify the bundled help catalog and real keyboard navigation on both consoles."""
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import FG, glyph_text_origin, run

ROOT = Path(__file__).resolve().parents[1]


def verify_catalog():
    path = ROOT / "kernel/user/help_catalog.inc"
    rows = [json.loads("[" + line.strip()[1:-2] + "]")
            for line in path.read_text().splitlines() if line.strip().startswith("{")]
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
        key("slash")
        type_text("traceroute")
        key("ret")
        wait(lambda: panel("Comandos: 1"), "filter selects traceroute")
        key("ret")
        wait(lambda: panel("traceroute --no-geo 10.0.2.2"), "traceroute example")
        key("esc")
        wait(lambda: panel("Comandos: 1"), "escape returns to filtered catalog")
        key("esc")
        key("slash")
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
        command("help nonexistent")
        wait(lambda: regular("comando no incluido"), "unknown command error")
        command("echo afterhelp")
        wait(lambda: regular("afterhelp"), "console still accepts input")


if __name__ == "__main__":
    verify_catalog()
    if sys.argv[1:] == ["--catalog-only"]:
        raise SystemExit(0)
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        for graphical in (False, True):
            with tempfile.TemporaryDirectory(prefix="kos-help-") as work:
                run(iso, seed, graphical, Path(work), scenario=Probe(graphical))
        print(f"Ring 3 help: PASS ({cpus} vCPU, text and graphical terminal)", flush=True)
