#!/usr/bin/env python3
"""Actual disk-loaded Ring 3 apps; private socket peer, no Internet."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from threading import Event

from browser_entropy_test import authorized_iso
from browser_runtime_test import build
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from ring3_trace_fixture import trace_fixture
from shell_scrollback_test import run, glyph_text_origin

ROUTE = b"\x05route\x04test\x00\x00\x01\x00\x01"
MISSING = b"\x07missing\x04test\x00\x00\x01\x00\x01"
SLOW = b"\x04slow\x04test\x00\x00\x01\x00\x01"
APP = "/home/users/0/d.uelf"


class Scenario:
    def __init__(self, binary, trusted):
        self.binary = binary
        self.trusted = trusted
        self.completed = Event()

    def prepare(self, disk, temp):
        self.vga = temp / "dns-vga.bin"
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", disk, folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", disk, folder], check=True)
        subprocess.run(["mcopy", "-i", disk, self.binary, "::" + APP], check=True)

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on"]

    def exercise(self, shot, qmp, type_text, key):
        if not self.trusted:
            def screen():
                qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
                data = self.vga.read_bytes()[::2]
                return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                                 for i in range(0, len(data), 80))

            def command(line):
                type_text(line)
                key("ret")

            command("run-kcc-user " + APP + " deny")
            wait(lambda: "DNS NO GRANT PASS" in screen() and "finished with code 0" in screen(),
                 "ordinary root cannot resolve", 15)
            command("run-dns-user " + APP + " noseed")
            wait(lambda: "DNS NO SEED PASS" in screen() and "finished with code 0" in screen(),
                 "explicit grant without seed cannot resolve", 15)
            create_account(command, screen, 'netguest', 'labpass')
            wait(lambda: "User added" in screen(), "disposable unprivileged user", 10)
            switch_account(command,screen,"netguest","labpass")
            wait(lambda: "netguest@kos:" in screen(), "standard user prompt", 10)
            command("run-dns-user " + APP + " noseed")
            wait(lambda: "root foreground protected shell required" in screen(), "non-root grant denied", 15)
            self.completed.set()
            return

        tabs = ProgressTabs(shot, qmp, type_text, key)
        tabs.prepare_second()
        def visible(text, seconds=15):
            return wait(lambda: glyph_text_origin(shot(), text) is not None, text, seconds)

        tabs.command("run-dns-user " + APP + " first")
        visible("FIRST READY")
        tabs.select(1, prompt=True)
        tabs.command("run-dns-user " + APP + " second")
        visible("SECOND READY", 8)
        visible("SECOND PASS")
        visible("finished with code 0")
        tabs.select(0)
        visible("FIRST READY")
        key("g")
        visible("FIRST PASS")
        visible("finished with code 0")
        self.completed.set()


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_dns_app_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-dns-app-") as work:
        binary = Path(work) / "d.uelf"
        build(binary, "dns_app_probe.c")
        trusted_iso = authorized_iso(iso, Path(work))
        for cpu in (1, 4):
            os.environ["KOS_QEMU_CPUS"] = str(cpu)
            for trusted in (False, True):
                scenario = Scenario(binary, trusted)
                queries = []
                with tempfile.TemporaryDirectory(prefix="kos-dns-app-vm-") as vm, \
                        trace_fixture(dns_queries=queries,
                                      guest_completed=scenario.completed) as (fd, _):
                    run(trusted_iso if trusted else iso, seed, trusted, Path(vm),
                        trace_fd=fd, scenario=scenario)
                if trusted:
                    if not {ROUTE, MISSING, SLOW} <= set(queries) or set(queries) - {ROUTE, MISSING, SLOW}:
                        raise RuntimeError(f"Unexpected private resolver questions: {queries!r}")
                elif queries:
                    raise RuntimeError("DNS packet emitted without a grant or authorized seed")
                case = "two apps, foreign handles denied, A/NXDOMAIN, cancellation" if trusted else "no grant/seed, non-root, zero DNS"
                print(f"DNS application: PASS ({cpu} vCPU; {case})", flush=True)
