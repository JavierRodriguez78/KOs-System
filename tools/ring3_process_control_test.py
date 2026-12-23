#!/usr/bin/env python3
"""Exercise verified control commands from both shells, including a live GUI peer."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import FG, glyph_text_origin, run

NAMES = ("kill", "suspend", "resume")

class Probe:
    def __init__(self, mode, graphical=False):
        self.mode = mode
        self.graphical = graphical

    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        images = {name: subprocess.check_output(["mtype", "-i", str(disk), f"::/bin/{name}.uelf"])
                  for name in NAMES}
        assert len(set(images.values())) == 3
        assert all(image[:7] == b"\x7fELF\x01\x01\x01" for image in images.values())
        if self.mode == "missing":
            for name in NAMES:
                subprocess.run(["mdel", "-i", str(disk), f"::/bin/{name}.uelf"], check=True)
        if self.mode == "foreign":
            for i, name in enumerate(NAMES):
                foreign = work / f"{name}.uelf"
                foreign.write_bytes(images[NAMES[(i+1) % len(NAMES)]])
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(foreign), f"::/bin/{name}.uelf"], check=True)
        if self.graphical:
            for folder in ("::/home/users", "::/home/users/0"):
                if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                    subprocess.run(["mmd", "-i", str(disk), folder], check=True)
            source = work / "hold.c"
            source.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
int main(void) {
    if (__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_PROCESS_CONTROL),
                              0x80000001u, KOS_SC_CONTROL_KILL, 0) != KOS_SC_E_ACCESS) return 7;
    puts("CONTROL PEER READY");
    for (;;) __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_SLEEP_TICKS), 10, 0, 0);
    return 0;
}
""")
            subprocess.run(["mcopy", "-i", str(disk), str(source), "::/home/users/0/hold.c"], check=True)

    def qemu_args(self, _work):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def visible(text):
            if not self.graphical:
                return text in screen()
            frame = shot()
            return glyph_text_origin(frame, text, FG) or (
                len(text) > 5 and glyph_text_origin(frame, text[1:], FG))

        def enter(command):
            type_text(command)
            key("ret")

        account = "root"
        if self.mode == "user":
            enter("su user user")
            account = "user"
            wait(lambda: screen().rstrip().splitlines()[-1].startswith("user@kos:"), "user session")

        def command(line, marker, seconds=30):
            enter("clear")
            wait(lambda: not visible(marker), "fresh screen")
            if self.graphical:
                # The compositor can draw the cleared body before the shell
                # has restored its input prompt. Do not lose the first key.
                wait(lambda: glyph_text_origin(shot(), "@kos:", FG), "redrawn prompt")
                time.sleep(0.4)
                type_text(line)
                try:
                    wait(lambda: glyph_text_origin(shot(), line, FG), "complete input echo", 3)
                except RuntimeError:
                    # No Enter was sent: reset only this unfinished line.
                    for _ in range(len(line) + 1):
                        key("backspace")
                    type_text(line)
                    wait(lambda: glyph_text_origin(shot(), line, FG), "complete retyped input", 5)
                key("ret")
            else:
                enter(line)
            try:
                wait(lambda: visible(marker), f"{line}: {marker}", seconds)
                if not self.graphical:
                    wait(lambda: screen().rstrip().splitlines()[-1].startswith(account + "@kos:") and
                         screen().rstrip().endswith(("#", "$")), "prompt returned", 20)
            except RuntimeError as err:
                if self.graphical:
                    qmp("screendump", filename="/tmp/kos-process-control-failed.ppm")
                    raise
                raise RuntimeError(screen()) from err
            time.sleep(0.35)

        for name in NAMES:
            for path in (name, f"/bin/{name}.uelf"):
                if self.mode in ("missing", "foreign"):
                    command(path + " 1", f"install matching /bin/{name}.uelf")
                else:
                    # 1 is a kernel task or missing; neither is controllable.
                    command(path + " 1", f"{name}: not found or permission denied")
            if self.mode not in ("missing", "foreign"):
                command(name + " invalid", f"Usage: {name}")
        if not self.graphical:
            return

        # Actual user program launched in the first GUI tab; authorized
        # operations in the second use its live PID from the ps display.
        tabs = ProgressTabs(shot, qmp, type_text, key)
        tabs.prepare_second()
        enter("cd /home/users/0")
        time.sleep(0.5)
        command("kcc-user --project -o hold.uelf ./hold.c", "hold.uelf (", 60)
        enter("run-kcc-user ./hold.uelf")
        wait(lambda: visible("CONTROL PEER READY"), "independent Ring 3 process")
        tabs.select(1, prompt=True)
        command("ps", "kcc-program")
        frame = shot()
        origin = glyph_text_origin(frame, "kcc-program", FG)
        assert origin is not None
        found = []
        # Kernel boot allocates fewer than 512 threads in this disposable VM.
        # Read the decimal PID directly from the row, not a guessed target.
        for tid in range(1, 512):
            pid = str(0x80000000 | tid)
            pos = glyph_text_origin(frame, pid + " 0 ", FG) or \
                  glyph_text_origin(frame, pid[1:] + " 0 ", FG)
            if pos and pos[1] == origin[1]:
                found.append(tid)
        assert len(found) == 1, found
        tid = f"{found[0]:x}"
        command("suspend " + tid, "suspend: request accepted")
        command("ps", "stopped")
        command("/bin/resume.uelf " + tid, "resume: request accepted")
        command("ps", "kcc-program")
        assert not visible("stopped")
        command("/bin/kill.uelf " + tid, "kill: request accepted")
        command("kill " + tid, "kill: not found or permission denied")
        tabs.select(0)
        wait(lambda: visible("stopped (Ctrl+C)") or visible("stopped by process control"), "cancelled peer returns")
        command("echo shell-ready", "shell-ready")

if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)
    for count in counts:
        os.environ["KOS_QEMU_CPUS"] = str(count)
        for mode, gui in (("normal", False), ("normal", True), ("missing", False),
                          ("foreign", False), ("user", False)):
            with tempfile.TemporaryDirectory(prefix="kos-process-control-") as raw:
                run(iso, seed, gui, Path(raw), scenario=Probe(mode, gui))
            print(f"Installed process control: PASS ({count} vCPU, {mode}, {'GUI' if gui else 'text'})", flush=True)
