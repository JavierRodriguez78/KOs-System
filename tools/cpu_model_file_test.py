#!/usr/bin/env python3
"""Model files of variable size in QEMU (#274, kernel/docs/cpu_model_file.md).

Copies the seed disk, puts model files on it (valid ones of several sizes
and damaged ones), boots KOs and, in a terminal:
  - `cpumodel test`: the self-checks shared with the host tests, now with
    the model files (reference vectors of two nets, refusals, a large net
    read in parts);
  - `cpumodel file PATH` for each file: loaded from disk in parts, or
    refused with the status the Python reference gives.

usage: cpu_model_file_test.py ISO SEED [--cpus N]
"""
import argparse
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_model_file as mf                      # noqa: E402
from cpu_telemetry_test import Desktop, serial_matches          # noqa: E402

TOOLS = Path(__file__).resolve().parent
MEAN, SCALE = [50.0, 1.0, 100.0, 50.0, 30.0, 50.0], [30.0, 1.5, 100.0, 30.0, 30.0, 30.0]


def files():
    """name -> (bytes, the status the reference gives)"""
    out = {}

    def add(name, data):
        try:
            mf.parse(data)
            status = "ok"
        except mf.FormatError as e:
            status = e.status
        out[name] = (data, status)

    with tempfile.TemporaryDirectory() as d:          # the trained 6-8-5 of #81, converted
        p = Path(d) / "m.mdl"
        subprocess.run([sys.executable, "-B", str(TOOLS / "cpu_model_file.py"), "convert",
                        str(TOOLS / "cpu_model_v1.json"), str(p)], check=True, stdout=subprocess.DEVNULL)
        add("m685.mdl", p.read_bytes())
    for name, hidden in (("deep.mdl", (16, 12)), ("big.mdl", (256, 256)), ("huge.mdl", (1000, 1000))):
        add(name, mf.pack(mf.random_layers((6, *hidden, 5), 274), MEAN, SCALE))
    deep = out["deep.mdl"][0]
    add("trunc.mdl", deep[:-7])
    damaged = bytearray(deep)
    damaged[len(deep) // 2] ^= 0x10
    add("crc.mdl", bytes(damaged))
    nan = bytearray(deep)
    struct.pack_into("<f", nan, mf.HEADER_BYTES + 4 * 40, float("nan"))
    nan[mf.CRC_OFFSET:mf.CRC_OFFSET + 4] = bytes(4)
    nan[mf.CRC_OFFSET:mf.CRC_OFFSET + 4] = struct.pack("<I", zlib.crc32(bytes(nan)))
    add("nan.mdl", bytes(nan))
    add("old.mdl", (TOOLS.parent / "kernel/include/process/cpu_model_testdata.hpp").read_bytes()[:404])
    return out


def model_result_pattern(name):
    # The guest writes its status and file size in one logical record.
    # A partial "bad-c" or interrupted line must never be treated as a verdict.
    return (rf"(?m)^cpumodel: file /{re.escape(name)} status=[a-z-]+ "
            r"(?:bytes=[0-9]+|shape=[0-9-]+ params=[0-9]+ bytes=[0-9]+ model=[0-9]+ "
            r"trained=[0-9]+ input=(?:sample|mean) result=[a-z-]+ change_pp=-?[0-9]+)$")


class Terminal(Desktop):
    def typ(self, text):
        for ch in text:
            self.char(ch)
        self.key("ret")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--cpus", type=int, default=int(os.environ.get("KOS_QEMU_CPUS", "2")))
    args = p.parse_args()
    models = files()
    problems = []
    with tempfile.TemporaryDirectory(prefix="kos-model-file-") as d:
        work = Path(d)
        seed = work / "seed.img"
        seed.write_bytes(args.seed.read_bytes())
        for name, (data, _) in models.items():
            (work / name).write_bytes(data)
        env = dict(os.environ, MTOOLS_NO_VFAT="1")
        subprocess.run(["mcopy", "-i", str(seed), *(str(work / n) for n in models), "::/"], check=True, env=env)
        (work / "vm").mkdir()
        with Terminal(args.iso.resolve(), seed, work / "vm", args.cpus) as t:
            status = t.command("cpumodel", r"cpumodel: 6-8-5.*")
            assert "no change proposed" in status
            t.command("cpumodel test extra", r"Usage: cpumodel .*")
            test = t.command("/bin/cpumodel.uelf test", r"cpumodel: test .*")
            files_line = serial_matches(r"cpumodel: files .*", t.log())[-1]
            results = {}
            for name in models:
                results[name] = t.command(f"cpumodel file /{name}", model_result_pattern(name), settle=1.0)
    print(files_line)
    print(test)
    fields = dict(kv.split("=", 1) for kv in files_line.split() if "=" in kv)
    if not (files_line.endswith("PASS") and fields.get("failed") == "0" and fields.get("vectors") == fields.get("actions")
            and int(fields.get("vectors", 0)) == 48):
        problems.append(f"KOs model file self-check: {files_line}")
    if not test.endswith("PASS"):
        problems.append(f"KOs model self-check: {test}")
    for name, (data, want) in models.items():
        line = results[name]
        print(f"{name:10} {len(data):8} bytes, reference {want:15} KOs: {line.split(' ', 3)[3]}")
        got = re.search(r"status=(\S+)", line).group(1)
        if int(re.search(r"bytes=(\d+)", line).group(1)) != len(data):
            problems.append(f"{name}: wrong byte count: {line}")
        if got != want:
            problems.append(f"{name}: KOs says {got}, the reference {want}")
        if got == "ok" and "result=ok" not in line:
            problems.append(f"{name}: loaded but no decision: {line}")
    m685 = results["m685.mdl"]
    if "shape=6-8-5" not in m685 or "params=101" not in m685 or "trained=1" not in m685 or "model=1" not in m685:
        problems.append(f"m685.mdl: {m685}")
    for line in problems:
        print("FAIL:", line)
    print(f"model files in KOs: {'FAIL' if problems else 'PASS'} ({args.cpus} vCPU)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
