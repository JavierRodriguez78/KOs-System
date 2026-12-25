#!/usr/bin/env python3
"""The learned weights on disk (#477, kernel/docs/cpu_weights.md).

usage:
  cpu_weights.py check HOST_TEST    the C++ file is the one cpu_model_file.py packs
  cpu_weights.py read SOURCE        the learned and previous weights in a
                                    directory or a disk image
"""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import zlib

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_file as mf  # noqa: E402

NAMES = ("learned.mdl", "previous.mdl", "learned.tmp")
FILE_BYTES = 516


def describe(data):
    try:
        m = mf.parse(data)
    except mf.FormatError as e:
        return {"valid": False, "error": str(e), "bytes": len(data)}
    return {"valid": True, "model_version": m["model_version"], "trained": m["trained"],
            "widths": m["widths"], "crc": f"{zlib.crc32(data[:52] + bytes(4) + data[56:]):08x}"}


def read(source):
    source = Path(source)
    out = {}
    with tempfile.TemporaryDirectory(prefix="kos-weights-") as tmp:
        folder = source
        if source.is_file():
            folder = Path(tmp)
            for name in NAMES:
                subprocess.run(["mcopy", "-n", "-i", str(source), f"::/var/lib/cpuadapt/{name}", str(folder / name)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for name in NAMES:
            path = folder / name
            out[name] = describe(path.read_bytes()) if path.exists() else None
    return out


def check(host_test):
    hexed = subprocess.run([host_test, "--encode"], capture_output=True, text=True, check=True).stdout.strip()
    data = bytes.fromhex(hexed)
    assert len(data) == FILE_BYTES, len(data)
    m = mf.parse(data)
    assert m["widths"] == [6, 8, 5] and m["model_version"] == 476 and m["trained"], m
    again = mf.pack(m["layers"], m["mean"], m["scale"], m["model_version"], trained=True)
    assert again == data, "cpu_model_file.py packs other bytes"
    print("cpu_weights.py check: the C++ file reads and packs the same in Python")
    return 0


def main(argv):
    if len(argv) == 2 and argv[0] == "check":
        return check(argv[1])
    if len(argv) == 2 and argv[0] == "read":
        print(json.dumps(read(argv[1]), indent=1))
        return 0
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
