#!/usr/bin/env python3
"""Build a new FAT32 seed or fixture; initialize a runtime copy only if absent."""
import argparse
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import tempfile
import sys

sys.dont_write_bytecode = True
from system_bin import selected_binaries

SEED = "kos-seed.img"
FIXTURE = "kos-vfat-fixture.img"
ROOT = Path(__file__).resolve().parents[1]
FIXTURES = ROOT / "tools/fixtures/vfat"
MIB = 1024 * 1024


def run(*args, short=False):
    env = dict(os.environ, LC_ALL="C.UTF-8")
    env.pop("MTOOLS_NO_VFAT", None)
    if short:
        env["MTOOLS_NO_VFAT"] = "1"
    # All images being populated are new. Cancel rather than accept an
    # interactive rename/overwrite if their input names collide.
    subprocess.run(args, env=env, input=b"q\n", check=True, timeout=60)


def plain_file(path):
    try:
        info = path.lstat()
    except FileNotFoundError:
        return False
    if not stat.S_ISREG(info.st_mode):
        raise ValueError(f"Not a regular file (links and devices are refused): {path}")
    return True


def checked_entries(directory):
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError(f"Expected a real directory: {directory}")
    entries = sorted(directory.iterdir())
    for source in entries:
        if source.is_symlink():
            raise ValueError(f"Source links are not supported: {source}")
        if source.is_dir():
            checked_entries(source)
        elif not plain_file(source):
            raise FileNotFoundError(source)
    return entries


def copy_files(image, directory, dest):
    files = checked_entries(directory)
    if files:
        run("mcopy", "-s", "-i", image, *files, dest)


def populate(image, source, apps, fixture, system_bins=()):
    dirs = ("/BIN", "/ETC", "/ETC/INIT.D", "/USR", "/USR/SHARE", "/USR/SHARE/DESKTOP",
            "/USR/SHARE/SOUNDS", "/HOME", "/HOME/EXAMPLES")
    run("mmd", "-i", image, *("::" + name for name in dirs), short=True)
    names = set()
    for app in apps:
        leaf = app.upper()[:8] + ".ELF"
        if not re.fullmatch(r"[a-z0-9_]+", app) or leaf in names:
            raise ValueError(f"Invalid or duplicate 8.3 executable name: {app!r}")
        names.add(leaf)
        binary = source / "bin" / (app + ".elf")
        if not plain_file(binary):
            raise FileNotFoundError(binary)
        run("mcopy", "-i", image, binary, "::/BIN/" + leaf, short=True)
    for entry, binary in selected_binaries(system_bins):
        # The manifest supplies the exact VFAT filename. Never use 8.3 or
        # accept an arbitrary destination or an alias as the installed path.
        run("mcopy", "-i", image, binary, "::" + entry.path)
    for name in ("NETWORK.CFG", "SERVICES.CFG"):
        config = source / "etc" / name
        if not plain_file(config):
            raise FileNotFoundError(config)
        run("mcopy", "-i", image, config, "::/ETC/" + name, short=True)
    init = source / "etc/init.d/RC.LOCAL"
    if not plain_file(init):
        raise FileNotFoundError(init)
    # Keep the old 8.3 name and publish the exact name used by the VFAT-aware init.
    run("mcopy", "-i", image, init, "::/ETC/INIT.D/RC.LOC", short=True)
    run("mcopy", "-i", image, init, "::/ETC/INIT.D/RC.LOCAL")
    init_config = source / "etc/init.d/SERVICES.CFG"
    if not plain_file(init_config):
        raise FileNotFoundError(init_config)
    run("mcopy", "-i", image, init_config, "::/ETC/INIT.D/SERVICES.CFG", short=True)
    desktop = source / "usr/share/desktop"
    for entry in checked_entries(desktop):
        if entry.is_file() and entry.suffix == ".desktop":
            # The desktop scans these boot entries by enumeration. Keep its
            # established short filenames even though other assets use VFAT.
            leaf = entry.stem.upper() + ".DES"
            if not re.fullmatch(r"[A-Z0-9_]{1,8}\.DES", leaf):
                raise ValueError(f"Desktop entry needs a unique 8.3 name: {entry.name}")
            run("mcopy", "-i", image, entry, "::/USR/SHARE/DESKTOP/" + leaf, short=True)
    copy_files(image, source / "usr/share/sounds", "::/USR/SHARE/SOUNDS/")
    copy_files(image, source / "home/examples", "::/HOME/EXAMPLES/")
    if fixture:
        existing = {p.name.casefold() for p in (source / "home/examples").iterdir()}
        if any(p.name.casefold() in existing for p in checked_entries(FIXTURES)):
            raise ValueError("A VFAT fixture name collides with an installed example")
        copy_files(image, FIXTURES, "::/HOME/EXAMPLES/")


def build(outdir, source, apps, fixture, system_bins=()):
    outdir.mkdir(parents=True, exist_ok=True)
    if outdir.is_symlink() or not outdir.is_dir():
        raise ValueError(f"Expected a real build artifact directory: {outdir}")
    dest = outdir / (FIXTURE if fixture else SEED)
    if plain_file(dest) and dest.stat().st_nlink != 1:
        raise ValueError(f"Refusing to replace linked image: {dest}")
    # mkfs and all writes target a new file in a private directory. No
    # partial output is left behind if building or verification fails.
    with tempfile.TemporaryDirectory(prefix=".kos-image-", dir=outdir) as stage:
        image = Path(stage) / "new.img"
        with image.open("xb") as file:
            file.truncate(128 * MIB)
        run("mkfs.fat", "-F", "32", "-n", "KOSVFAT" if fixture else "KOS_DISK", image)
        populate(image, source, apps, fixture, system_bins)
        run("fsck.fat", "-n", image)
        os.replace(image, dest)
    print(dest)


def initialize(seed, destination):
    if plain_file(destination):
        print(f"Keeping existing disk: {destination}")
        return
    if not plain_file(seed):
        raise FileNotFoundError(seed)
    # An atomic no-replace publish: if another process already created the
    # working disk, reuse it even if it is FAT16. Never open it for writing.
    with tempfile.TemporaryDirectory(prefix=".kos-init-", dir=destination.parent) as stage:
        image = Path(stage) / "new.img"
        shutil.copyfile(seed, image)
        try:
            os.link(image, destination)
        except FileExistsError:
            if not plain_file(destination):
                raise
            print(f"Keeping existing disk: {destination}")
        else:
            print(f"Initialized a new disk: {destination}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="action", required=True)
    generation = modes.add_parser("build")
    generation.add_argument("--outdir", type=Path, required=True)
    generation.add_argument("--source", type=Path, required=True)
    generation.add_argument("--apps", nargs="+", required=True)
    generation.add_argument("--fixture", action="store_true")
    generation.add_argument("--system-bin", nargs=2, action="append", default=[], metavar=("NAME", "ELF"))
    copy = modes.add_parser("init")
    copy.add_argument("seed", type=Path)
    copy.add_argument("destination", type=Path)
    args = parser.parse_args()
    if args.action == "build":
        build(args.outdir, args.source, args.apps, args.fixture, args.system_bin)
    else:
        initialize(args.seed, args.destination)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        raise SystemExit(f"KOs disk image: {error}") from None
