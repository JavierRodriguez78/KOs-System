#!/usr/bin/env python3
"""Verify normal, redacted e1000 statistics and Ring 3 isolation."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import switch_account
from context_menu_test import wait
from ring3_trace_fixture import trace_fixture
from shell_scrollback_test import FG, glyph_text_origin, run

NAMES = ("netstats", "rxsnap")
ABI_SOURCE = r"""#include <stdio.h>
#include <kos/e1000_stats.h>
int main(int argc, char **argv) {
    kos_e1000_stats_t s;
    uint32_t *words = (uint32_t*)&s;
    int i;
    uint32_t op = KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_E1000_STATS);
    if (sizeof(s) != 100 || argc != 2) return 80;
    for (i=0;i<25;i++) words[i]=0x12345678u;
    if (__builtin_kos_syscall(op,(uint32_t)&s,99,1) != KOS_SC_E_ARGUMENT) return 81;
    if (__builtin_kos_syscall(op,(uint32_t)&s,100,2) != KOS_SC_E_VERSION) return 82;
    for (i=0;i<25;i++) if (words[i]!=0x12345678u) return 83;
    if (__builtin_kos_syscall(op,0,100,1) != KOS_SC_E_ADDRESS) return 84;
    if (__builtin_kos_syscall(op,0x00100000u,100,1) != KOS_SC_E_ADDRESS) return 85;
    if (kos_user_e1000_stats(&s) != KOS_SC_OK) return 86;
    if (s.size!=100 || s.version!=1 || s.reserved!=0) return 87;
    if (argv[1][0]=='1') {
        if (s.flags!=(KOS_E1000_ACTIVE|KOS_E1000_LINK_UP) || !s.tx_reclaimed || !s.rx_delivered) return 88;
    } else {
        for (i=2;i<25;i++) if (words[i]!=0) return 89;
    }
    puts("DIAGNOSTIC ABI PASS");
    return 0;
}
"""
# QEMU e1000 maps its BAR to 0x15000000 in the kernel. A CPL3 access to
# that mapped supervisor-only page must fault; never read it successfully.
FAULT_SOURCE = r"""int main(void) {
    unsigned int *reg=(unsigned int*)0x15000000u;
    return (int)(*reg & 255u);
}
"""

class Probe:
    def __init__(self, mode, graphical=False, nic=False):
        self.mode = mode
        self.graphical = graphical
        self.nic = nic

    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        self.serial = work / "serial.log"
        images = {name: subprocess.check_output(["mtype", "-i", str(disk), f"::/bin/{name}.uelf"])
                  for name in NAMES}
        assert images["netstats"] != images["rxsnap"]
        assert all(image[:7] == b"\x7fELF\x01\x01\x01" for image in images.values())
        if self.mode == "missing":
            for name in NAMES:
                subprocess.run(["mdel", "-i", str(disk), f"::/bin/{name}.uelf"], check=True)
        if self.mode == "foreign":
            for name, other in (("netstats", "rxsnap"), ("rxsnap", "netstats")):
                file = work / f"{name}.uelf"
                file.write_bytes(images[other])
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(file), f"::/bin/{name}.uelf"], check=True)
        if self.mode == "normal" and not self.graphical:
            for folder in ("::/home/users", "::/home/users/0"):
                if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                    subprocess.run(["mmd", "-i", str(disk), folder], check=True)
            for name, source in (("diag.c", ABI_SOURCE), ("fault.c", FAULT_SOURCE)):
                file = work / name
                file.write_text(source)
                subprocess.run(["mcopy", "-i", str(disk), str(file), f"::/home/users/0/{name}"], check=True)

    def qemu_args(self, _work):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def visible(text):
            if not self.graphical: return text in screen()
            frame = shot()
            return glyph_text_origin(frame, text, FG) or (
                len(text) > 5 and glyph_text_origin(frame, text[1:], FG))

        def enter(line):
            type_text(line)
            key("ret")

        account = "root"
        if self.mode == "user":
            switch_account(enter,screen,"user","user")
            account = "user"
            wait(lambda: screen().rstrip().splitlines()[-1].startswith("user@kos:"), "user session")

        def prompt():
            return (screen().rstrip().splitlines()[-1].startswith(account + "@kos:") and
                    screen().rstrip().endswith(("#", "$")))

        def command(line, marker, seconds=30):
            enter("clear")
            wait(lambda: not visible(marker), "fresh screen")
            if self.graphical:
                wait(lambda: glyph_text_origin(shot(), "@kos:", FG), "redrawn prompt")
                time.sleep(0.4)
                type_text(line)
                try:
                    wait(lambda: glyph_text_origin(shot(), line, FG), "complete input echo", 3)
                except RuntimeError:
                    for _ in range(len(line)+1): key("backspace")
                    type_text(line)
                    wait(lambda: glyph_text_origin(shot(), line, FG), "retyped input", 5)
                key("ret")
            else: enter(line)
            try:
                wait(lambda: visible(marker), f"{line}: {marker}", seconds)
                if not self.graphical: wait(prompt, "prompt returned", 20)
            except RuntimeError as err:
                if self.graphical:
                    qmp("screendump", filename=f"/tmp/kos-netdiag-failed-{os.environ['KOS_QEMU_CPUS']}.ppm")
                    raise
                raise RuntimeError(screen()) from err
            time.sleep(0.35)

        def no_raw():
            assert "e1000: RX register snapshot" not in self.serial.read_text(errors="replace")

        def counters():
            text = screen()
            tx = re.search(r"^TX queued=\d+ complete=(\d+)", text, re.M)
            rx = re.search(r"^RX delivered=\d+ descriptors=(\d+)", text, re.M)
            recovery = re.search(r"^Recovery watchdog=\d+ reset=(\d+) failed=\d+$", text, re.M)
            assert tx and rx and recovery, text
            return tuple(int(match[1]) for match in (tx,rx,recovery))

        if self.mode in ("missing", "foreign"):
            for name in NAMES:
                for path in (name, f"/bin/{name}.uelf"):
                    command(path, f"install matching /bin/{name}.uelf")
            no_raw()
            return

        command("netstats", "Recovery watchdog=" if self.nic else "netstats: e1000 inactive")
        if self.nic and not self.graphical:
            before = counters()
        if self.nic and self.mode == "normal":
            command("ping -c 2 10.0.2.2", "2 probes, 2 replies")
        command("/bin/netstats.uelf", "Recovery watchdog=" if self.nic else "netstats: e1000 inactive")
        if self.nic and not self.graphical and self.mode == "normal":
            after = counters()
            assert after[0]-before[0] >= 2 and after[1]-before[1] >= 2 and after[2]==before[2], (before,after)
            print(f"Cached software counter delta TX={after[0]-before[0]}, RX={after[1]-before[1]}", flush=True)

        for path in ("rxsnap", "/bin/rxsnap.uelf"):
            command(path, "rxsnap: redacted software counters only" if self.nic else "rxsnap: e1000 inactive")
            if self.nic:
                wait(lambda: visible("RX delivered="), "redacted RX counters")
                if not self.graphical:
                    assert "TX queued=" not in screen() and "0x" not in screen()
            no_raw()
        command("netstats extra", "usage: netstats")
        command("rxsnap extra", "usage: rxsnap")

        if self.mode == "normal" and not self.graphical:
            enter("cd /home/users/0")
            time.sleep(0.5)
            command("kcc-user --project -o diag.uelf ./diag.c", "diag.uelf (", 60)
            command("run-kcc-user ./diag.uelf " + ("1" if self.nic else "0"), "DIAGNOSTIC ABI PASS", 45)
            if self.nic:
                assert "mapped_virtual" in self.serial.read_text(errors="replace")
                command("kcc-user --project -o fault.uelf ./fault.c", "fault.uelf (", 60)
                command("run-kcc-user ./fault.uelf", "isolated process faulted")
                command("netstats", "Recovery watchdog=")
            no_raw()

if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)
    for count in counts:
        os.environ["KOS_QEMU_CPUS"] = str(count)
        for mode, gui, nic in (("normal", False, True), ("normal", True, True),
                                ("normal", False, False), ("normal", True, False),
                                ("missing", False, False), ("foreign", False, False),
                                ("user", False, True)):
            scenario = Probe(mode, gui, nic)
            with tempfile.TemporaryDirectory(prefix="kos-netdiag-bin-") as raw:
                if nic:
                    with trace_fixture(ping=True) as (fd, hops):
                        run(iso, seed, gui, Path(raw), trace_fd=fd, scenario=scenario)
                        if mode == "normal": assert len(hops) >= 2
                else:
                    run(iso, seed, gui, Path(raw), scenario=scenario)
            print(f"Installed e1000 diagnostics: PASS ({count} vCPU, {mode}, {'GUI' if gui else 'text'}, {'e1000' if nic else 'no NIC'})", flush=True)
