#!/usr/bin/env python3
"""Check a generated template and boot an isolated fixture without touching disk.img."""
import argparse
import hashlib
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from disk_image import FIXTURES, initialize
from vfat_shell_test import host, until

REPO = Path(__file__).resolve().parents[1]
GUEST = "::/HOME/EXAMPLES/"


def digest(path):
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError(f"Expected a regular file: {path}")
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            sha.update(chunk)
    return sha.hexdigest()


def read_short(image, path):
    return subprocess.check_output(
        ["mtype", "-i", image, path],
        env=dict(os.environ, MTOOLS_NO_VFAT="1", LC_ALL="C.UTF-8"),
        stderr=subprocess.STDOUT,
    )


def boot(iso, image, work):
    serial = work / "boot.log"
    with (work / "qemu.stderr").open("wb") as errors:
        with subprocess.Popen([
            "qemu-system-i386", "-snapshot", "-boot", "d", "-m", "256", "-smp", "1",
            "-accel", "tcg", "-display", "none", "-nic", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-cdrom", str(iso),
            "-drive", f"file={image},format=raw,if=ide",
        ], stderr=errors) as vm:
            def alive():
                log = serial.read_text(errors="replace") if serial.exists() else ""
                if vm.poll() is not None:
                    raise RuntimeError(f"QEMU exited early: {log}")
                return "FAT32 mounted on:" in log and "BOOT STAGE: Complete" in log
            try:
                until(alive, time.monotonic() + 50, "FAT32 mount and KOs startup")
            except Exception:
                print(serial.read_text(errors="replace") if serial.exists() else "")
                print((work / "qemu.stderr").read_text(errors="replace"))
                raise
            finally:
                vm.terminate()
                vm.wait(timeout=8)


def verify(iso, seed, fixture, work):
    untouched = {image: digest(image) for image in (seed, fixture)}
    for image in (seed, fixture):
        host("fsck.fat", "-n", image)
        for binary in ("INIT", "KCC", "LS", "HELLO"):
            if read_short(image, f"::/BIN/{binary}.ELF")[:4] != b"\x7fELF":
                raise RuntimeError(f"Invalid short application {binary}")
        if read_short(image, "::/ETC/SERVICES.CFG") != (REPO / "disk/etc/SERVICES.CFG").read_bytes():
            raise RuntimeError("Legacy boot configuration missing")
        asset = REPO / "disk/home/examples/Guías de KOs/Primeros pasos.txt"
        if host("mtype", "-i", image, GUEST + "Guías de KOs/Primeros pasos.txt") != asset.read_bytes():
            raise RuntimeError("Long-name installation content missing")
    for item in sorted(FIXTURES.rglob("*")):
        if item.is_file() and host("mtype", "-i", fixture, GUEST + item.relative_to(FIXTURES).as_posix()) != item.read_bytes():
            raise RuntimeError(f"Fixture content mismatch: {item}")
    if host("mtype", "-i", seed, GUEST + "LEEME.txt") != (REPO / "disk/home/examples/LEEME.txt").read_bytes():
        raise RuntimeError("The original examples are missing from the seed")
    if subprocess.run(["mtype", "-i", seed, GUEST + "VFAT8.TXT"],
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0:
        raise RuntimeError("The test fixture leaked into the installation template")

    # Exercise exactly the initializer used by CMake on temporary disks only.
    runtime = work / "new-runtime.img"
    initialize(seed, runtime)
    if digest(seed) != digest(runtime) or os.path.samefile(seed, runtime):
        raise RuntimeError("Runtime must be a separate initial copy")
    working = work / "existing-runtime.img"
    with working.open("xb") as file:
        file.truncate(32 * 1024 * 1024)
    host("mkfs.fat", "-F", "16", working)
    marker = work / "USER.TXT"
    marker.write_bytes(b"persistent data")
    host("mcopy", "-i", working, marker, "::/")
    before = digest(working)
    initialize(seed, working)
    if digest(working) != before or host("mtype", "-i", working, "::/USER.TXT") != marker.read_bytes():
        raise RuntimeError("An existing FAT16 working disk was changed")
    link = work / "not-a-runtime.img"
    link.symlink_to(working)
    try:
        initialize(seed, link)
    except ValueError:
        pass
    else:
        raise RuntimeError("The initializer followed a symlink")
    boot(iso, fixture, work)
    if any(digest(image) != before for image, before in untouched.items()):
        raise RuntimeError("A packaged image was changed by the test")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("seed", type=Path)
    parser.add_argument("fixture", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-image-test-") as directory:
        verify(args.iso.resolve(strict=True), args.seed, args.fixture, Path(directory))
    print("VFAT images: PASS (boot, 8.3, long resources, and untouched FAT16)")


if __name__ == "__main__":
    main()
