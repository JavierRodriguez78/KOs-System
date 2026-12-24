#!/usr/bin/env python3
"""Build a freestanding i386 probe and exercise it in protected KOs."""
import os
from pathlib import Path
import struct
import subprocess
from ci_compile import compile_command
import sys
import tempfile

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import run

ROOT = Path(__file__).resolve().parents[1]
KERNEL = ROOT / "kernel"
# Public ELF flags for the protected .uelf format; no loader changes.
KCC_FLAGS = 0x4B4F5301


def build(output, probe="web_runtime_probe.c", extra=()):
    cc = os.environ.get("CC", "gcc")
    ld = os.environ.get("LD", "ld")
    flags = ["-m32", "-march=i386", "-Os", "-std=gnu11", "-ffreestanding",
             "-fno-builtin", "-fno-pie", "-fno-pic", "-fno-stack-protector",
             "-fno-asynchronous-unwind-tables", "-Wall", "-Wextra", "-Werror",
             "-I", str(KERNEL / "include")]
    sources = [KERNEL / "user" / name
               for name in ("crt0.S", "web_runtime.c", "web_utf8.c", probe, *extra)]
    sources.append(KERNEL / "src/lib/libc/string.c")
    objects = []
    for source in sources:
        obj = output.parent / (source.stem + ".o")
        subprocess.run(compile_command(cc, *flags, "-c", source, "-o", obj), check=True)
        objects.append(obj)
    subprocess.run([ld, "-m", "elf_i386", "-z", "max-page-size=0x1000",
                    "--build-id=none", "-T", KERNEL / "user/user_i386.ld",
                    "-o", output, *objects], check=True)
    data = fix_header(output.read_bytes())
    output.write_bytes(data)
    if subprocess.check_output(["nm", "-u", output]).strip():
        raise RuntimeError("unresolved ELF symbols")
    return data


def fix_header(data):
    if (len(data) < 52 or len(data) > 256 * 1024 or
            data[:7] != b"\x7fELF\x01\x01\x01" or
            struct.unpack_from("<HH", data, 16) != (2, 3) or
            struct.unpack_from("<I", data, 36) != (0,)):
        raise RuntimeError("unexpected i386 ELF format or probe size")
    return data[:36] + struct.pack("<I", KCC_FLAGS) + data[40:]


class Probe:
    def __init__(self, binary):
        self.binary = binary

    def prepare(self, disk, temp):
        self.vga = temp / "vga.dump"
        fixture = temp / "input.txt"
        fixture.write_bytes(b"KOS WEB\n")
        root = "::/home/users/0"
        for path in ("::/home/users", root):
            if subprocess.run(["mdir", "-i", disk, path], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", disk, path], check=True)
        for file in (fixture, self.binary):
            subprocess.run(["mcopy", "-i", disk, file, f"{root}/{file.name}"], check=True)

    def qemu_args(self, _temp):
        return []

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            return self.vga.read_bytes()[::2]

        type_text("run-kcc-user /home/users/0/web.uelf /home/users/0/input.txt")
        key("ret")
        try:
            wait(lambda: b"WEB RUNTIME PASS" in screen(), "Ring 3 runtime result", 30)
        except RuntimeError as err:
            display = screen()
            rows = [display[i:i + 80].decode("ascii", "replace").rstrip()
                    for i in range(0, len(display), 80)]
            raise RuntimeError("\n".join(rows)) from err
        type_text("echo runtime-ready")
        key("ret")
        def returned():
            text = screen()
            return any(text[i:i+80].startswith(b"runtime-ready") for i in range(0, len(text), 80))
        wait(returned, "shell after probe", 30)


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: browser_runtime_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-web-runtime-") as work:
        root = Path(work)
        for name in ("first", "second"):
            (root / name).mkdir()
        binary = root / "first/web.uelf"
        first = build(binary)
        if first != build(root / "second/web.uelf"):
            raise RuntimeError("ELF differs across identical builds")
        print(f"Static reproducible ELF32: {len(first)} bytes, no unresolved symbols", flush=True)
        for cpu in ("1", "4"):
            os.environ["KOS_QEMU_CPUS"] = cpu
            with tempfile.TemporaryDirectory(prefix="kos-web-runtime-vm-") as vm:
                run(iso, seed, False, Path(vm), scenario=Probe(binary))
            print(f"Web runtime: PASS ({cpu} vCPU)", flush=True)


if __name__ == "__main__":
    main()
