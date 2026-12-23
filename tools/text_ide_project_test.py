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


def run(iso, seed, work, cpus=1, isolated=False):
    image = work / "text-ide.img"
    shutil.copyfile(seed, image)
    host("mmd", "-i", image, "::/home/existing")
    original = work / "original.c"
    original.write_bytes(b"keep original\n")
    host("mcopy", "-i", image, original, "::/home/existing/main.c")
    if isolated:
        prepare_isolated(image, work, text_mode=True)
    qmp, serial, screen_file = (work / s for s in ("qmp.sock", "serial.log", "vga.bin"))

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with subprocess.Popen([
        "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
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
                            elif c == '"':
                                key("shift", "apostrophe")
                            else:
                                key({" ": "spc", ".": "dot", "-": "minus"}.get(c, c))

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
                    for k in ("down",) * (2 if isolated else 4) + ("ret",):
                        key(k)
                    wait(lambda: "Starting text shell" in log(), "text-mode boot", 45)
                    time.sleep(0.9)
                    for part in ("root", "root"):
                        type_text(part)
                        key("ret")
                    type_text("ide")
                    key("ret")
                    visible("New program:")
                    if isolated:
                        def open_project(path):
                            key("f3")
                            if "Save the changes?" in screen():
                                key("n")
                            visible("Open:")
                            type_text(path)
                            key("ret")
                            visible("Project opened")

                        assert "Execution mode: PROTECTED" in log()
                        open_wizard()
                        type_text("canceltext")
                        key("esc")
                        open_wizard()
                        type_text("texto seguro")
                        key("ret")
                        visible("Author (optional):")
                        key("ret")
                        visible("/home/users/0")
                        key("ret")
                        visible("main.uelf")
                        key("ret")
                        visible("Create project.kcc and main.c?")
                        key("y")
                        visible("Save the changes?")
                        key("n")
                        visible("Project created")
                        key("f9")
                        visible("program finished with code 0", 60)
                        key("spc")
                        open_project("/home/users/0/ring project/project name.kcc")
                        key("f5")
                        visible("Build OK:", 60)
                        key("f9")
                        visible("ring3-hello", 60)
                        visible("argument ok")
                        visible("program finished with code 37")
                        key("spc")
                        open_project("/home/users/0/bad/project.kcc")
                        key("f5")
                        visible("Build failed", 60)
                        visible("missing_value")
                        key("f8")
                        visible("/home/users/0/bad/src/broken.h")
                        visible("Ln 2/")
                        key("f9")
                        visible("Build failed", 60)
                        key("f3")
                        visible("Open:")
                        type_text("/etc/network.cfg")
                        key("ret")
                        visible("Source access denied")
                        key("f3")
                        visible("Open:")
                        type_text("/home/examples/hola.c")
                        key("ret")
                        visible("/home/examples/hola.c")
                        key("f2")
                        visible("Cannot save outside your own directory")
                        key("f3")
                        visible("Open:")
                        type_text("/home/users/0/plain.c")
                        key("ret")
                        visible("/home/users/0/plain.c")
                        key("home")
                        key("spc")
                        key("f2")
                        visible("Saved /home/users/0/plain.c")
                        key("f9")
                        visible("program finished with code 19", 60)
                        key("spc")
                        key("f10")
                        visible("root@kos:")
                        type_text("ide.elf")
                        key("ret")
                        visible("Ring 0 programs are disabled")
                        type_text('"/home/users/0/ring project/demo.uelf"')
                        key("ret")
                        visible("Ring 3 program finished with code 8")
                        q("quit")
                        vm.wait(timeout=8)
                    else:
                        run_wizard_regression(open_wizard, fields, type_text, key, visible, q, vm)

        except Exception:
            print(log()[-6500:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)

    if isolated:
        verify_isolated(image, text_mode=True)
        return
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


def run_wizard_regression(open_wizard, fields, type_text, key, visible, q, vm):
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

def prepare_isolated(image, work, text_mode=False):
    sample = "ring project" if text_mode else "ring"
    for directory in ("users", "users/0", f"users/0/{sample}", "users/0/bad", "users/0/bad/src"):
        host("mmd", "-i", image, f"::/home/{directory}")
    if text_mode:
        plain = work / "plain.c"
        plain.write_text("int main(void) { return 19; }\n")
        host("mcopy", "-i", image, plain, "::/home/users/0/plain.c")
    manifest = work / "project.kcc"
    source = work / "main.c"
    header = work / "broken.h"
    for project, entry in ((sample, "main.c"), ("bad", "src/main.c")):
        folder = f"::/home/users/0/{project}"
        manifest.write_text(f"format=1\nname={project}\ntarget=ring3\nentry={entry}\n"
                            "output=demo.uelf\nrun.cwd=.\nrun.arg=verification\n")
        source.write_text(
            '#include <stdio.h>\nint main(int argc, char **argv) {\n'
            '  puts("ring3-hello");\n'
            '  if (argc != 2 || argv[1][0] != 118) return 8;\n'
            '  puts("argument ok"); return 37;\n}\n'
            if project == sample else '#include "broken.h"\nint main(void) { return calculate(); }\n'
        )
        host("mcopy", "-i", image, manifest, folder + ("/project name.kcc" if project == sample else "/project.kcc"))
        host("mcopy", "-i", image, source, folder + "/" + entry)
        if project == "bad":
            header.write_text("int calculate(void) {\n    return missing_value;\n}\n")
            host("mcopy", "-i", image, header, folder + "/src/broken.h")


def verify_isolated(image, text_mode=False):
    import struct
    sample = "ring project" if text_mode else "ring"
    raw = host("mtype", "-i", image, f"::/home/users/0/{sample}/demo.uelf")
    if raw[:4] != b"\x7fELF" or struct.unpack_from("<I", raw, 36)[0] != 0x4B4F5301:
        raise RuntimeError("Not a marked KCC Ring 3 ELF")
    off = struct.unpack_from("<I", raw, 28)[0]
    count = struct.unpack_from("<H", raw, 44)[0]
    flags = [struct.unpack_from("<I", raw, off + n * 32 + 24)[0] for n in range(count)]
    if flags != [5, 6]:
        raise RuntimeError(f"Expected separate RX and RW segments, got {flags}")
    if b"demo.uelf" in host("mdir", "-i", image, "::/home/users/0/bad").lower():
        raise RuntimeError("A failed build wrote an executable")
    if text_mode:
        created = host("mtype", "-i", image, "::/home/users/0/texto seguro/project.kcc")
        if b"target=ring3" not in created or b"output=main.uelf" not in created:
            raise RuntimeError("Protected wizard did not persist a Ring 3 project")
        if b"main.uelf" not in host("mdir", "-i", image, "::/home/users/0/texto seguro").lower():
            raise RuntimeError("Protected wizard project did not build")
        if b"canceltext" in host("mdir", "-i", image, "::/home/users/0").lower():
            raise RuntimeError("Cancel left a directory behind in protected mode")
        if host("mtype", "-i", image, "::/home/users/0/plain.c") != b" int main(void) { return 19; }\n":
            raise RuntimeError("Protected edit did not persist")
    host("fsck.fat", "-n", image)


def run_isolated(iso, seed, work, cpus):
    run(iso, seed, work, cpus, isolated=True)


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
