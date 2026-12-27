#!/usr/bin/env python3
"""Exercise the verified demo and one-shot private exec frontend."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import (FG, TAB_ACCENT, TAB_WIDTH, ROOT_PROMPT,
    focused_terminal_input, glyph_text_origin, run, submit_terminal_command)

class Probe:
    def __init__(self, mode="normal", graphical=False):
        self.mode = mode
        self.graphical = graphical

    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        for name in ("runuser", "run-kcc-user"):
            elf = subprocess.check_output(["mtype", "-i", str(disk), f"::/bin/{name}.uelf"])
            assert elf[:7] == b"\x7fELF\x01\x01\x01"
        folders = ["::/home/users", "::/home/users/0"]
        if self.mode == "user": folders.append("::/home/users/1001")
        for folder in folders:
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)
        for name, body in (("args.c", r"""#include <stdio.h>
#include <kos/user_syscall.h>
int main(int argc, char **argv) {
    if (argc != 3 || argv[1][0] != 'u' || argv[1][3] != ' ' || argv[2][0]) return 8;
    if (__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_EXEC_REQUEST),
                             0, sizeof(kos_user_exec_request_t), 0) != KOS_SC_E_ACCESS) return 9;
    printf("quoted [%s] empty [%s]\\n", argv[1], argv[2]);
    puts("EXEC DENIAL PASS");
    return 37;
}
"""), ("hold.c", r"""#include <stdio.h>
#include <kos/user_syscall.h>
int main(void) {
    puts("EXEC HOLD");
    for (;;) __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_SLEEP_TICKS), 1, 0, 0);
    return 0;
}
""")):
            file = work / name
            file.write_text(body.replace('\\\\n', '\\n'))
            subprocess.run(["mcopy", "-i", str(disk), str(file), f"::/home/users/0/{name}"], check=True)
            if self.mode == "user":
                subprocess.run(["mcopy", "-i", str(disk), str(file), f"::/home/users/1001/{name}"], check=True)
        private = work / "run-kcc-user.uelf"
        private.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/run-kcc-user.uelf"]))
        subprocess.run(["mcopy", "-i", str(disk), str(private), "::/home/users/0/run-kcc-user.uelf"], check=True)
        if self.mode == "missing":
            for name in ("runuser", "run-kcc-user"):
                subprocess.run(["mdel", "-i", str(disk), f"::/bin/{name}.uelf"], check=True)
        if self.mode == "foreign":
            foreign = work / "foreign.uelf"
            foreign.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/traceroute.uelf"]))
            for name in ("runuser", "run-kcc-user"):
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(foreign), f"::/bin/{name}.uelf"], check=True)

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
            # The first column is clipped by the graphical terminal border.
            frame = shot()
            return glyph_text_origin(frame, text, FG) or (
                len(text) > 5 and glyph_text_origin(frame, text[1:], FG))

        home = False
        first_tab = None
        def gui_args():
            if home:
                return {"prompt": "root@kos:~# ", "path_cols": (9,)}
            return {"prompt": ROOT_PROMPT}

        def gui_ready(frame):
            return focused_terminal_input(frame, first_tab, 0, "", **gui_args())

        if self.graphical:
            # The mouse sprite must not overlap exact glyph checks.
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": 0}},
                {"type": "abs", "data": {"axis": "y", "value": 0}},
            ])
            def find_prompt():
                frame = shot()
                w, _, rgb = frame
                offset = rgb.find(TAB_ACCENT * (TAB_WIDTH - 1))
                if offset < 0:
                    return None
                pos = (offset // 3 % w, offset // 3 // w)
                return pos if focused_terminal_input(frame, pos, 0, "") else None
            first_tab = wait(find_prompt, "focused runuser terminal")

        def enter(line):
            if self.graphical:
                submit_terminal_command(shot, type_text, key, first_tab, 0, line,
                                        **gui_args())
            else:
                type_text(line)
                key("ret")

        def returned():
            if self.graphical:
                wait(lambda: gui_ready(shot()), "runuser focused prompt returned", 20)

        account = "root"
        def command(line, marker, seconds=30):
            try:
                enter("clear")
                wait(lambda: not visible(marker) and (
                    not self.graphical or gui_ready(shot())), "fresh screen and prompt")
                enter(line)
                wait(lambda: visible(marker), f"{line}: {marker}", seconds)
                if self.graphical:
                    returned()
                else:
                    wait(lambda: screen().rstrip().splitlines()[-1].startswith(account + "@kos:") and
                         screen().rstrip().endswith(("#", "$")), "prompt returned", 20)
            except RuntimeError as err:
                if self.graphical:
                    # Preserve the guest framebuffer in hosted CI evidence, not
                    # just in the discarded job /tmp directory.
                    evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", "/tmp"))
                    evidence.mkdir(parents=True, exist_ok=True)
                    qmp("screendump", filename=str(evidence / "kos-runuser-bin-failed.ppm"))
                    raise
                raise RuntimeError(screen()) from err
            if not self.graphical:
                time.sleep(0.7)

        if self.mode == "user":
            enter("cd /home/users/0")
            time.sleep(0.7)
            command("kcc-user --project -o rootonly.uelf ./args.c", "rootonly.uelf (", 60)
            switch_account(enter,screen,"user","user")
            account = "user"
            wait(lambda: screen().rstrip().splitlines()[-1].startswith("user@kos:"),
                 "standard user prompt", 20)
            enter("cd /home/users/1001")
            time.sleep(0.7)
            command("kcc-user --project -o own.uelf ./args.c", "own.uelf (", 60)
            command('/bin/run-kcc-user.uelf ./own.uelf "uno dos" ""', "EXEC DENIAL PASS")
            assert "finished with code 37" in screen()
            command("run-kcc-user /home/users/0/rootonly.uelf", "choose a .uelf output")
            command("/bin/run-kcc-user.uelf /bin/runuser.uelf", "choose a .uelf output")
            return

        if self.mode != "normal":
            for name in ("runuser", "/bin/runuser.uelf"):
                command(name, "install matching /bin/runuser.uelf")
            for name in ("run-kcc-user", "/bin/run-kcc-user.uelf"):
                command(name + " /home/users/0/demo.uelf", "install matching /bin/run-kcc-user.uelf")
            return

        command('runuser "uno dos"', "argv: uno dos")
        command('/bin/runuser.uelf "otro argumento"', "argv: otro argumento")
        if not self.graphical: assert "runuser: exit 42" in screen()
        enter("cd /home/users/0")
        if self.graphical:
            home = True
            returned()
        else:
            time.sleep(0.7)
        command('kcc-user --project -o "quoted program.uelf" ./args.c', "quoted program.uelf (", 60)
        command('run-kcc-user "./quoted program.uelf" "uno dos" ""', "EXEC DENIAL PASS")
        if not self.graphical:
            assert "quoted [uno dos] empty []" in screen() and "finished with code 37" in screen()
        command('/bin/run-kcc-user.uelf "./quoted program.uelf" "uno dos" ""', "EXEC DENIAL PASS")
        if not self.graphical: assert "finished with code 37" in screen()
        command("run-kcc-user /bin/runuser.uelf", "choose a .uelf output")
        command("run-kcc-user ./run-kcc-user.uelf", "missing or unmarked KCC build")
        command("run-kcc-user ./missing.uelf", "missing or unmarked KCC build")
        command("kcc-user --project -o hold.uelf ./hold.c", "hold.uelf (", 60)
        enter("/bin/run-kcc-user.uelf ./hold.uelf")
        wait(lambda: visible("EXEC HOLD" if not self.graphical else "XEC HOLD"), "foreground child running")
        key("ctrl", "c")
        wait(lambda: visible("stopped (Ctrl+C)"), "foreground cancellation")
        if self.graphical:
            returned()
        else:
            time.sleep(0.7)
        command("echo shell-ready", "shell-ready")


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)
    for count in counts:
        os.environ["KOS_QEMU_CPUS"] = str(count)
        for mode, gui in (("normal", False), ("normal", True), ("missing", False), ("foreign", False), ("user", False)):
            with tempfile.TemporaryDirectory(prefix="kos-runuser-bin-") as work:
                run(iso, seed, gui, Path(work), scenario=Probe(mode, gui))
            print(f"Installed runuser/private exec: PASS ({count} vCPU, {mode}, {'GUI' if gui else 'text'})", flush=True)
