#!/usr/bin/env python3
"""Boot the graphical Explorer with an isolated disk and real widget events."""
import argparse
import json
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from vfat_shell_test import host, until

FOLDER = "::/Carpeta de edición"
FIRST = "Mismo prefijo con espacios archivo uno.txt"
SECOND = "Mismo prefijo con espacios archivo dos.C"
DEEP = "Directorio con ruta de prueba " + "x" * 140


def prepare(work, image):
    with image.open("wb") as disk:
        disk.truncate(128 * 1024 * 1024)
    host("mkfs.fat", "-F", "32", "-s", "1", image)
    host("mmd", "-i", image, "::/BIN", "::/USR", "::/USR/SHARE", "::/USR/SHARE/DESKTOP", FOLDER)
    host("mmd", "-i", image, FOLDER + "/" + DEEP)
    host("mmd", "-i", image, "::/home", "::/home/users", "::/home/users/0", "::/home/users/4242")
    marker = work / "EXPLTEST.FLG"
    marker.write_bytes(b"E")
    host("mcopy", "-i", image, marker, "::/")
    desktop = work / "files.desktop"
    desktop.write_text("[Desktop Entry]\nName=File Browser\nExec=builtin:files\nX-KOS-Autostart=true\n")
    host("mcopy", "-i", image, desktop, "::/USR/SHARE/DESKTOP/")
    payload = work / "payload"
    for filename, body in ((FIRST, b"AAAA\n"), (SECOND, b"BBBB\n"), ("Archivo vacío.txt", b""), ("No editable.bin", b"\x00\x80")):
        payload.write_bytes(body)
        host("mcopy", "-i", image, payload, FOLDER + "/" + filename)


def run(iso, work):
    image = work / "explorer.img"
    prepare(work, image)
    serial = work / "serial.log"
    qmp = work / "qmp.sock"
    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""
    with (work / "qemu.stderr").open("wb") as errors:
        with subprocess.Popen([
            "qemu-system-i386", "-boot", "d", "-m", "256", "-smp", "1",
            "-accel", "tcg", "-display", "none", "-nic", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off",
            "-cdrom", str(iso), "-drive", f"file={image},format=raw,if=ide,cache=writethrough",
        ], stderr=errors) as vm:
            try:
                until(qmp.exists, time.monotonic() + 10, "QMP socket")
                with socket.socket(socket.AF_UNIX) as sock:
                    sock.settimeout(8)
                    sock.connect(str(qmp))
                    with sock.makefile("rwb") as stream:
                        json.loads(stream.readline())
                        def cmd(name, **args):
                            stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                            stream.flush()
                            while True:
                                reply = json.loads(stream.readline())
                                if "error" in reply:
                                    raise RuntimeError(reply["error"])
                                if "return" in reply:
                                    return reply["return"]
                        cmd("qmp_capabilities")
                        until(lambda: "Kernel: services started" in log(), time.monotonic() + 40, "boot")
                        time.sleep(0.9)
                        for key in ("tab", *"root", "ret"):
                            cmd("send-key", keys=[{"type": "qcode", "data": key}], **{"hold-time": 45})
                            time.sleep(0.12)
                        until(lambda: "vfat-explorer: " in log(), time.monotonic() + 35, "Explorer assertions")
                        if "vfat-explorer: PASS" not in log():
                            raise RuntimeError("The guest reported an Explorer failure")
                        cmd("quit")
                        vm.wait(timeout=8)
            except Exception:
                print(log()[-6500:])
                print((work / "qemu.stderr").read_text(errors="replace"))
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)

    listing = host("mdir", "-i", image, FOLDER).decode(errors="replace")
    if "Sección nueva" not in listing or SECOND not in listing or FIRST in listing or "Texto renombrado" in listing:
        raise RuntimeError(listing)
    if host("mtype", "-i", image, FOLDER + "/" + SECOND) != b"BBBB\n":
        raise RuntimeError("Second file modified")
    if "Más profundo" not in host("mdir", "-i", image, FOLDER + "/" + DEEP).decode(errors="replace"):
        raise RuntimeError("The folder in the long absolute path was not persisted")
    dest = FOLDER + "/Sección nueva/"
    if host("mtype", "-i", image, dest + SECOND) != b"BBBB\n":
        raise RuntimeError("Copy did not preserve the file's bytes")
    if host("mtype", "-i", image, dest + "Archivo vacío.txt") != b"":
        raise RuntimeError("Empty file was not preserved")
    host("fsck.fat", "-n", image)
    print("VFAT Explorer: PASS (UI events, IDE, mutations and clean FAT32)")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    args = parser.parse_args()
    iso = args.iso.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="vfat-explorer-") as directory:
        run(iso, Path(directory))


if __name__ == "__main__":
    main()
