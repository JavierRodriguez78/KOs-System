#!/usr/bin/env python3
"""Checks that ELF files are of the expected architecture (#379).

usage: check_elf_arch.py --class ELF32|ELF64 --machine "Intel 80386" FILE...

Uses readelf -h when it is installed (the names are readelf's "Class:" and
"Machine:"), otherwise reads the ELF header itself. Exit 1 on a mismatch, so
a build directory cannot hand out an artefact of the other architecture.
"""
import argparse
import shutil
import struct
import subprocess
import sys

MACHINES = {3: "Intel 80386", 62: "Advanced Micro Devices X86-64"}
CLASSES = {1: "ELF32", 2: "ELF64"}


def from_header(path):
    with open(path, "rb") as f:
        head = f.read(20)
    if len(head) < 20 or head[:4] != b"\x7fELF":
        return None, None
    machine = struct.unpack("<H" if head[5] == 1 else ">H", head[18:20])[0]
    return CLASSES.get(head[4], f"class {head[4]}"), MACHINES.get(machine, f"machine {machine}")


def from_readelf(readelf, path):
    p = subprocess.run([readelf, "-h", path], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if p.returncode:
        return None, None
    fields = {}
    for line in p.stdout.splitlines():
        key, _, value = line.strip().partition(":")
        fields[key] = value.strip()
    return fields.get("Class"), fields.get("Machine")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--class", dest="cls", required=True)
    ap.add_argument("--machine", required=True)
    ap.add_argument("files", nargs="+")
    a = ap.parse_args()
    readelf = shutil.which("readelf")
    bad = 0
    for path in a.files:
        try:
            cls, machine = from_readelf(readelf, path) if readelf else from_header(path)
        except OSError as e:
            print(f"{path}: {e.strerror}")
            bad += 1
            continue
        if cls is None:
            print(f"{path}: not an ELF file")
            bad += 1
        elif (cls, machine) != (a.cls, a.machine):
            print(f"{path}: {cls}, {machine}; expected {a.cls}, {a.machine}")
            bad += 1
        else:
            print(f"{path}: {cls}, {machine}: OK")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
