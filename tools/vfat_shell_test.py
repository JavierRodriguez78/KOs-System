#!/usr/bin/env python3
"""Boot both shells with disposable disks (ISO needs KOS_VFAT_READ_TEST=ON)."""
import argparse
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

REPO = Path(__file__).resolve().parents[1]
FOLDER = "::/Documentos de prueba/Copia de trabajo"
ENV = dict(os.environ, LC_ALL="C.UTF-8")
ENV.pop("MTOOLS_NO_VFAT", None)


def host(*args):
    return subprocess.check_output(args, env=ENV, stderr=subprocess.STDOUT)


def prepare(work, image):
    with image.open("wb") as disk:
        disk.truncate(128 * 1024 * 1024)
    host("mkfs.fat", "-F", "32", "-s", "1", image)
    marker = work / "SHELLTST.FLG"
    payload = work / "payload"
    marker.write_bytes(b"S")
    payload.write_bytes(b"LFN PASS")
    host("mmd", "-i", image, "::/BIN", "::/Documentos de prueba", FOLDER)
    host("mcopy", "-i", image, marker, "::/")
    host("mcopy", "-i", image, payload, FOLDER + "/Texto de edición.txt")
    payload.write_bytes(b"OLD")
    host("mcopy", "-i", image, payload, "::/PLAIN.TXT")
    for n in range(1, 14):
        host("mcopy", "-i", image, payload, FOLDER + f"/FILL{n:02}.TXT")
    host("mcopy", "-i", image, payload, FOLDER + "/EDICI_~1.TXT")
    for name in ("ls", "cat", "cd", "mkdir", "mv", "rm"):
        host("mcopy", "-i", image, REPO / f"disk/bin/{name}.elf", f"::/BIN/{name.upper()}.ELF")


def until(fn, deadline, description):
    while time.monotonic() < deadline:
        value = fn()
        if value:
            return value
        time.sleep(0.06)
    raise RuntimeError("Timed out: " + description)


def run(iso, work, mode, fixture):
    image = work / f"{mode}.img"
    shutil.copyfile(fixture, image)
    serial = work / f"{mode}.log"
    errors = work / f"{mode}.stderr"
    qmp = work / f"{mode}.sock"

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with errors.open("wb") as err:
        with subprocess.Popen([
            "qemu-system-i386", "-boot", "d", "-m", "256", "-smp", "1",
            "-accel", "tcg", "-display", "none", "-nic", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off",
            "-cdrom", str(iso), "-drive", f"file={image},format=raw,if=ide,cache=writethrough",
        ], stderr=err) as vm:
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

                        def keys(*seq):
                            for key in seq:
                                cmd("send-key", keys=[{"type": "qcode", "data": key}], **{"hold-time": 45})
                                time.sleep(0.12)

                        cmd("qmp_capabilities")
                        if mode == "text":
                            # GRUB gfxterm menu: interrupt its five-second timeout.
                            time.sleep(2.5)
                            keys("down", "down", "ret")
                        target = "Starting text shell" if mode == "text" else "Kernel: services started"
                        until(lambda: target in log(), time.monotonic() + 40, target)
                        time.sleep(0.9)
                        if mode == "text":
                            keys(*"root", "ret", *"root", "ret")
                        else:
                            # Fresh scratch disk bootstraps the stock test account.
                            keys("tab", *"root", "ret")
                        marker = "vfat-shell-" + mode
                        until(lambda: marker + ": " in log(), time.monotonic() + 30, marker)
                        if marker + ": PASS" not in log():
                            raise RuntimeError("Guest assertions failed: " + marker)
                        cmd("quit")
                        vm.wait(timeout=8)
            except Exception:
                print(log()[-6500:])
                print(errors.read_text(errors="replace"))
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)
    listing = host("mdir", "-i", image, FOLDER).decode(errors="replace")
    if "Sección nueva" not in listing or "Texto de edición.txt" in listing:
        raise RuntimeError(f"Unexpected {mode} disk contents:\n{listing}")
    host("fsck.fat", "-n", image)
    print(f"VFAT {mode}: PASS (shell commands and host disk checks)", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("--mode", choices=("both", "text", "graphics"), default="both")
    args = parser.parse_args()
    iso = args.iso.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="vfat-shell-") as directory:
        work = Path(directory)
        fixture = work / "base.img"
        prepare(work, fixture)
        for mode in ("text", "graphics") if args.mode == "both" else (args.mode,):
            run(iso, work, mode, fixture)


if __name__ == "__main__":
    main()
