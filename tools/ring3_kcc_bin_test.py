#!/usr/bin/env python3
"""Verify the installed protected compiler, permissions and explicit output."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import run


class CompilerProbe:
    def __init__(self, mode):
        self.mode = mode

    @staticmethod
    def host(*args):
        return subprocess.check_output(args)

    def prepare(self, disk, work):
        self.vga = work / "cells.bin"
        image = self.host("mtype", "-i", str(disk), "::/bin/kcc-user.uelf")
        assert image[:7] == b"\x7fELF\x01\x01\x01"
        for folder in ("::/home/users", "::/home/users/0", "::/home/users/0/build project"):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                self.host("mmd", "-i", str(disk), folder)
        # On this pre-home-migration baseline, provision the standard user's
        # private directory just as the existing Ring 3 file-IO fixtures do.
        if self.mode == "user":
            folder = "::/home/users/1001"
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                self.host("mmd", "-i", str(disk), folder)
        if self.mode in ("missing", "foreign"):
            if self.mode == "missing":
                self.host("mdel", "-i", str(disk), "::/bin/kcc-user.uelf")
            else:
                foreign = work / "foreign.uelf"
                foreign.write_bytes(self.host("mtype", "-i", str(disk), "::/bin/traceroute.uelf"))
                self.host("mcopy", "-o", "-i", str(disk), str(foreign), "::/bin/kcc-user.uelf")
        source = work / "main.c"
        source.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
#include <kos/gfx.h>
int main(int argc, char **argv) {
    if (argc != 2 || argv[1][0] != 118) return 8;
    unsigned char fake[64] = {0};
    int denied = __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_BUILD_PUBLISH),
                                       (unsigned)fake, sizeof(fake), 0);
    if (denied != KOS_SC_E_ACCESS && denied != KOS_SC_E_UNSUPPORTED) return 9;
    if (fopen("/bin/never-write.txt", "a")) return 10;
    if (fopen("/home/examples/never-write.txt", "a")) return 11;
    FILE *f = fopen("own.txt", "a");
    if (!f) return 12;
    fputs("private write OK\n", f);
    fclose(f);
    puts("KCC permissions PASS");
    return 37;
}
""")
        self.host("mcopy", "-i", str(disk), str(source), "::/home/users/0/build project/main.c")
        keep = work / "keep.uelf"
        keep.write_text("KEEP UNMARKED\n")
        self.host("mcopy", "-i", str(disk), str(keep), "::/home/users/0/build project/keep.uelf")
        copy = work / "kcc-user.uelf"
        copy.write_bytes(image)
        self.host("mcopy", "-i", str(disk), str(copy), "::/home/users/0/build project/kcc-user.uelf")

    def qemu_args(self, _work):
        return []

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def enter(line):
            for i, part in enumerate(line.split('"')):
                if i: key("shift", "apostrophe")
                type_text(part)
            key("ret")

        account = "root"
        def prompt():
            lines = screen().rstrip().splitlines()
            return bool(lines and lines[-1].startswith(account + "@kos:") and lines[-1].endswith(("#", "$")))

        def command(line, marker, seconds=30):
            enter("clear")
            wait(lambda: prompt() and marker not in screen(), "fresh shell screen", 20)
            enter(line)
            try:
                wait(lambda: marker in screen() and prompt(), f"{line}: {marker}", seconds)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
            time.sleep(0.35)

        if self.mode == "user":
            enter("su user user")
            account = "user"
            wait(prompt, "standard user prompt", 20)
            enter("cd /home/examples")
            wait(lambda: prompt() and "/home/examples" in screen(), "shared example directory", 20)
            command("kcc-user --project -o /home/users/1001/kcc-check.uelf ./hola.c",
                    "kcc: /home/users/1001/kcc-check.uelf (", 60)
            command("/bin/kcc-user.uelf --project -o /home/users/0/forbidden.uelf ./hola.c",
                    "choose a .uelf output")
            command("/bin/kcc-user.uelf --project -o /bin/forbidden.uelf ./hola.c",
                    "choose a .uelf output")
            command("ls /home/users/1001", "kcc-check.uelf")
            return

        enter('cd "/home/users/0/build project"')
        wait(lambda: prompt() and "build project#" in screen(), "long working directory")
        if self.mode != "normal":
            for name in ("kcc-user", "/bin/kcc-user.uelf"):
                command(f'{name} --project -o demo.uelf ./main.c',
                        "install matching /bin/kcc-user.uelf")
            command("ls", "keep.uelf")
            assert "demo.uelf" not in screen()
            return

        command("kcc-user --project -o demo.uelf ./main.c", "kcc: /home/users/0/build project/demo.uelf (", 60)
        command("./demo.uelf verification", "KCC permissions PASS", 45)
        assert "finished with code 37" in screen()
        command('/bin/kcc-user.uelf --project -o "second program.uelf" ./main.c',
                "kcc: /home/users/0/build project/second program.uelf (", 60)
        command('run-kcc-user "./second program.uelf" verification', "KCC permissions PASS", 45)
        assert "finished with code 37" in screen()
        command("cat own.txt", "private write OK")
        command("kcc-user --project -o keep.uelf ./main.c", "kcc: cannot write /home/users/0/build project/keep.uelf", 60)
        command("cat keep.uelf", "KEEP UNMARKED")

        for output in ("/bin/evil.uelf", "/home/examples/evil.uelf", "/home/users/1/evil.uelf",
                       "/home/users/0/../1/evil.uelf"):
            command(f"/bin/kcc-user.uelf --project -o {output} ./main.c", "choose a .uelf output")
        command("./kcc-user.uelf --project -o evil.uelf ./main.c", "missing or unmarked KCC build")
        command("/bin/kcc.elf", "Ring 0 programs are disabled")
        command("help kcc-user", "Estado: Instalado /bin (Ring 3)")
        command("ls", "second program.uelf")
        assert "evil.uelf" not in screen()


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    if sys.argv[3:] not in ([], ["--user-only"]):
        raise SystemExit("unknown KCC test mode")
    modes = ("user",) if sys.argv[3:] else ("normal", "missing", "foreign", "user")
    if os.environ.get("KOS_QEMU_CPUS"):
        cpus = [int(os.environ["KOS_QEMU_CPUS"])]
    else:
        cpus = (1, 4)
    for count in cpus:
        os.environ["KOS_QEMU_CPUS"] = str(count)
        for mode in modes:
            with tempfile.TemporaryDirectory(prefix="kos-kcc-bin-") as work:
                run(iso, seed, False, Path(work), scenario=CompilerProbe(mode))
            print(f"Installed KCC {mode}: PASS ({count} vCPU)", flush=True)
