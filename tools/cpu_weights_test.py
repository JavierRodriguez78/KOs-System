#!/usr/bin/env python3
"""The learned weights on disk (#477, kernel/docs/cpu_weights.md), in QEMU.

Five boots on one kept disk, with made-up experiences to learn from:

1. No learned weights: the test weights. `cpuadapt train` makes a candidate,
   saved as learned.mdl and offered to the service.
2. Loaded at boot, with the same version and CRC. A second candidate makes the
   first the previous; `cpuadapt model previous` brings the first back,
   exactly (CRC).
3. learned.mdl damaged on the disk: the previous weights.
4. A replacement cut after its third step (no learned.mdl, a whole
   learned.tmp): finished at boot.
5. Both files damaged: the test weights.

usage: cpu_weights_test.py ISO SEED [--cpus N] [--json FILE]
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import cpu_learn as L  # noqa: E402
import cpu_weights as W  # noqa: E402
from cpu_experience_test import Boot  # noqa: E402
from cpu_learn_train_test import disk_with  # noqa: E402
from cpu_telemetry_test import wait  # noqa: E402

STATUS = r"cpuadapt: result=\S+ .*rollback_errors=\d+"
ENV = dict(os.environ, MTOOLS_NO_VFAT="1")
DIR = "::/var/lib/cpuadapt/"


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


def status(b, args=""):
    return fields(b.command(f"cpuadapt {args}".strip(), STATUS, 1.0))


def after(b, args, marker, seconds):
    """A command, then a log line that it caused"""
    at = len(b.log())
    s = status(b, args)
    wait(lambda: marker in b.log()[at:], marker, seconds)
    return s


def get(disk, name, work):
    local = work / name
    subprocess.run(["mcopy", "-n", "-o", "-i", str(disk), DIR + name, str(local)], check=True, env=ENV)
    return local


def put(disk, local, name):
    subprocess.run(["mcopy", "-o", "-i", str(disk), str(local), DIR + name], check=True, env=ENV)


def damage(disk, name, work):
    local = get(disk, name, work)
    data = bytearray(local.read_bytes())
    data[300] ^= 0x40
    local.write_bytes(bytes(data))
    put(disk, local, name)


def boot(iso, disk, root, name, cpus, steps):
    work = root / name
    work.mkdir()
    out = {}
    with Boot(iso, disk, work, cpus) as b:
        wait(lambda: "CPU model weights (boot)" in b.log(), "the weights at boot", 120)
        out["log"] = re.findall(r"CPU model weights \(boot\)[^\n]*", b.log())
        out["boot"] = status(b)
        steps(b, out)
        b.cut()
    return out


def run(iso, seed, work, cpus):
    folder = work / "exp"
    L.synth(folder, 477)
    disk = disk_with(seed, work, folder)
    r = {}

    def train(b, out, tag):
        after(b, "train", "CPU model weights (saved)", 900)
        out[tag] = status(b)

    r["b1"] = boot(iso, disk, work, "b1", cpus, lambda b, o: train(b, o, "trained"))
    r["disk1"] = W.read(disk)

    def second(b, out):
        train(b, out, "trained")
        after(b, "model previous", "CPU model weights (rolled back)", 60)
        out["rolled_back"] = status(b)
    r["b2"] = boot(iso, disk, work, "b2", cpus, second)
    r["disk2"] = W.read(disk)

    damage(disk, "learned.mdl", work)
    r["b3"] = boot(iso, disk, work, "b3", cpus, lambda b, o: None)

    # As a replacement cut after step 3 leaves it: the new weights only in learned.tmp
    shutil.copyfile(get(disk, "previous.mdl", work), work / "learned.tmp")
    subprocess.run(["mdel", "-i", str(disk), DIR + "learned.mdl"], check=True, env=ENV)
    put(disk, work / "learned.tmp", "learned.tmp")
    r["b4"] = boot(iso, disk, work, "b4", cpus, lambda b, o: None)
    r["disk4"] = W.read(disk)

    damage(disk, "learned.mdl", work)
    damage(disk, "previous.mdl", work)
    r["b5"] = boot(iso, disk, work, "b5", cpus, lambda b, o: None)
    return r


def check(r):
    problems = []

    def expect(cond, text):
        if not cond:
            problems.append(text)

    b1, b2, b3, b4, b5 = r["b1"], r["b2"], r["b3"], r["b4"], r["b5"]
    s = b1["boot"]
    expect(s["weights_from"] == "test" and s["learned_file"] == "no-model" and s["weights"] == "test",
           f"boot 1: {s}")
    t = b1["trained"]
    expect(t["weights_from"] == "learned" and t["weights_version"] == "1" and t["saves"] == "1"
           and t["weights"] == "learned" and t["candidate"] == "1", f"boot 1, trained: {t}")
    d1 = r["disk1"]
    crc1 = t["weights_crc"]
    expect(d1["learned.mdl"] and d1["learned.mdl"]["valid"] and d1["learned.mdl"]["crc"] == crc1
           and d1["learned.mdl"]["model_version"] == 1 and d1["previous.mdl"] is None and d1["learned.tmp"] is None,
           f"disk after boot 1: {d1}")
    s = b2["boot"]
    expect(s["weights_from"] == "learned" and s["weights_version"] == "1" and s["weights_crc"] == crc1
           and s["weights"] == "learned", f"boot 2: {s}")
    t = b2["trained"]
    crc2 = t["weights_crc"]
    expect(t["weights_version"] == "2" and crc2 != crc1, f"boot 2, trained again: {t}")
    rb = b2["rolled_back"]
    expect(rb["rollbacks"] == "1" and rb["rollback_errors"] == "0" and rb["weights_version"] == "1"
           and rb["weights_crc"] == crc1 and rb["weights"] == "learned", f"model previous: {rb}")
    d2 = r["disk2"]
    expect(d2["learned.mdl"]["crc"] == crc1 and d2["learned.mdl"]["model_version"] == 1
           and d2["previous.mdl"]["crc"] == crc2 and d2["previous.mdl"]["model_version"] == 2,
           f"disk after going back: {d2}")
    s = b3["boot"]
    expect(s["weights_from"] == "previous" and s["learned_file"] == "bad-checksum" and s["weights_version"] == "2"
           and s["weights_crc"] == crc2, f"boot 3, learned damaged: {s}")
    s = b4["boot"]
    expect(s["recovered"] == "1" and s["weights_from"] == "learned" and s["weights_crc"] == crc2, f"boot 4, cut: {s}")
    d4 = r["disk4"]
    expect(d4["learned.tmp"] is None and d4["learned.mdl"]["crc"] == crc2, f"disk after boot 4: {d4}")
    s = b5["boot"]
    expect(s["weights_from"] == "test" and s["learned_file"] == "bad-checksum" and s["previous_file"] == "bad-checksum"
           and s["weights"] == "test", f"boot 5, both damaged: {s}")
    for name in ("b1", "b2", "b3", "b4", "b5"):
        print(f"{name}: {(r[name]['log'] or ['(no line)'])[0]}")
    print(f"candidates: version 1 crc {crc1}, version 2 crc {crc2}; going back restored crc {d2['learned.mdl']['crc']}")
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("iso", type=Path)
    ap.add_argument("seed", type=Path)
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--json", type=Path)
    ap.add_argument("--keep", type=Path)
    args = ap.parse_args()
    if args.keep:
        args.keep.mkdir(parents=True, exist_ok=True)
        r = run(args.iso, args.seed, args.keep, args.cpus)
    else:
        with tempfile.TemporaryDirectory(prefix="kos-weights-test-") as work:
            r = run(args.iso, args.seed, Path(work), args.cpus)
    if args.json:
        args.json.write_text(json.dumps(r, indent=1) + "\n")
    problems = check(r)
    for p in problems:
        print("FAIL:", p)
    print("cpu learned weights: " + ("FAIL" if problems else "PASS"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
