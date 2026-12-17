#!/usr/bin/env python3
"""Boot genuine VGA text mode, drive IDE by keyboard, and inspect its disposable FAT32 disk."""
import argparse
import json
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from ide_project_wizard_test import host


def run(iso, seed, work):
    image = work / "text-ide.img"
    shutil.copyfile(seed, image)
    host("mmd", "-i", image, "::/home/existing")
    original = work / "original.c"
    original.write_bytes(b"keep original\n")
    host("mcopy", "-i", image, original, "::/home/existing/main.c")
    qmp, serial, screen_file = (work / s for s in ("qmp.sock", "serial.log", "vga.bin"))

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with subprocess.Popen([
        "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", "1",
        "-boot", "d", "-cdrom", str(iso),
        "-drive", f"file={image},format=raw,if=ide,cache=writethrough",
        "-display", "none", "-nic", "none", "-monitor", "none",
        "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off",
    ]) as vm:
        try:
            wait(qmp.exists, "QMP socket")
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(8)
                sock.connect(str(qmp))
                with sock.makefile("rwb") as stream:
                    json.loads(stream.readline())

                    def q(name, **args):
                        stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                        stream.flush()
                        while True:
                            result = json.loads(stream.readline())
                            if "error" in result:
                                raise RuntimeError(result["error"])
                            if "return" in result:
                                return result["return"]

                    def key(*names):
                        q("send-key", keys=[{"type": "qcode", "data": name} for name in names],
                          **{"hold-time": 45})
                        time.sleep(0.11)

                    def type_text(text):
                        for c in text:
                            if c == "/":
                                key("slash")
                            else:
                                key({" ": "spc", ".": "dot"}.get(c, c))

                    def screen():
                        q("pmemsave", val=0xB8000, size=4000, filename=str(screen_file))
                        raw = screen_file.read_bytes()[::2]
                        return "\n".join(raw[i:i + 80].decode("ascii", "replace")
                                         for i in range(0, len(raw), 80))

                    def visible(fragment, seconds=25):
                        try:
                            wait(lambda: fragment in screen(), fragment, seconds)
                        except RuntimeError:
                            print(screen(), file=sys.stderr)
                            raise

                    def open_wizard():
                        key("f4")
                        visible("IDE actions")
                        key("ret")
                        visible("Project name/folder:")

                    def fields(name):
                        type_text(name)
                        key("ret")
                        visible("Author (optional):")
                        type_text("xavi")
                        key("ret")
                        visible("Parent (existing under /home):")
                        key("ret")
                        visible("Output ELF:")
                        for _ in range(len("main.elf")):
                            key("backspace")
                        type_text("demo.elf")
                        key("ret")
                        visible("Create project.kcc and main.c?")

                    q("qmp_capabilities")
                    time.sleep(2.5)
                    for k in ("down", "down", "ret"):
                        key(k)
                    wait(lambda: "Starting text shell" in log(), "text-mode boot", 45)
                    time.sleep(0.9)
                    for part in ("root", "root"):
                        type_text(part)
                        key("ret")
                    type_text("ide")
                    key("ret")
                    visible("New program:")
                    open_wizard()
                    type_text("canceltext")
                    key("esc")
                    open_wizard()
                    fields("existing")
                    key("y")
                    visible("Save the changes?")
                    key("n")
                    visible("already exists")
                    open_wizard()
                    fields("texto nuevo")
                    key("y")
                    visible("Save the changes?")
                    key("n")
                    visible("Project created")
                    key("f9")
                    visible("Hello from KOs!", 45)
                    visible("program finished with code 0", 45)
                    key("spc")
                    key("f3")
                    visible("Open:")
                    type_text("/home/texto nuevo/project.kcc")
                    key("ret")
                    visible("Project opened")
                    q("quit")
                    vm.wait(timeout=8)
        except Exception:
            print(log()[-6500:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)

    folder = "::/home/texto nuevo"
    manifest = host("mtype", "-i", image, folder + "/project.kcc").decode()
    expected = "format=1\nname=texto nuevo\nauthor=xavi\nentry=main.c\noutput=demo.elf\nrun.cwd=.\n"
    if manifest != expected:
        raise RuntimeError(f"Unexpected manifest: {manifest!r}")
    if b"int main(void)" not in host("mtype", "-i", image, folder + "/main.c"):
        raise RuntimeError("Starter source was not written")
    if not host("mtype", "-i", image, folder + "/demo.elf").startswith(b"\x7fELF"):
        raise RuntimeError("Expected persisted ELF")
    if host("mtype", "-i", image, "::/home/existing/main.c") != b"keep original\n":
        raise RuntimeError("Existing source was modified")
    listing = host("mdir", "-i", image, "::/home").decode().lower()
    if any(text in listing for text in ("canceltext", "kcct")):
        raise RuntimeError("Cancel or collision left a directory behind")
    host("fsck.fat", "-n", image)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("seed", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-text-ide-") as work:
        run(args.iso.resolve(strict=True), args.seed.resolve(strict=True), Path(work))
    print("Text IDE projects: PASS (F4, cancel, collision, create, run and reopen)")


if __name__ == "__main__":
    main()
