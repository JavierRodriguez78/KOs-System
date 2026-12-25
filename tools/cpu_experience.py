#!/usr/bin/env python3
"""Read the adaptive service's experiences from disk (#474, kernel/docs/cpu_experience.md).

  python3 tools/cpu_experience.py read DIR_OR_DISK_IMAGE [--csv FILE] [--json]
  python3 tools/cpu_experience.py selftest

DIR is a copy of /var/lib/cpuadapt; a disk image is read with mtools
(mcopy), without mounting it. Records with a wrong CRC, magic or value are
counted and left out, never guessed at.
"""
import argparse
import csv
import json
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

sys.dont_write_bytecode = True

MAGIC = 0x584B            # "KX"
FORMAT = 1
FEATURE_VERSION = 2       # cpu_model.md
RECORD = 64
SEGMENTS = 16
HORIZON = 5
NONE32, NONE16 = 0xFFFFFFFF, 0xFFFF
NO_PROPOSAL = -128
PARTIAL = 1
EXPLORED = 2                     # the quota changed at this step as a try (#475)
CHARGES = ("nobody", "rule", "model")
# Offsets in cpu_experience.cpp's Encode; the CRC-32 covers bytes 0..59
LAYOUT = struct.Struct("<HBBIIIBBbbHHhHIIIIHBBIIhBB")
FIELDS = ("magic", "format", "feature_version", "number", "boot", "seq", "cpus", "charge",
          "rule_pp", "model_pp", "cpu_permille", "background_permille", "quota_permille",
          "ready_tasks", "frame_us", "ram_free_kib", "ram_total_kib", "background_units",
          "frames", "windows", "frame_windows", "mean_frame_us", "background_units_sum",
          "quota_end_permille", "flags", "reserved")
assert LAYOUT.size == 60

# The same record as kernel/tests/telemetry/test_cpu_experience.cpp's golden()
GOLDEN = dict(number=42, boot=3, seq=7, cpus=2, charge=1, rule_pp=-5, model_pp=0,
              cpu_permille=950, background_permille=600, quota_permille=1000, ready_tasks=4,
              frame_us=40000, ram_free_kib=100000, ram_total_kib=131072, background_units=700,
              frames=25, windows=5, frame_windows=4, mean_frame_us=39000,
              background_units_sum=3500, quota_end_permille=950, flags=0)
GOLDEN_HEX = ("4b5801022a00000003000000070000000201fb00b6035802e8030400409c0000"
              "a086010000000200bc0200001900050458980000ac0d0000b60300003b9e838e")


def encode(e):
    body = LAYOUT.pack(MAGIC, FORMAT, FEATURE_VERSION, e["number"], e["boot"], e["seq"], e["cpus"],
                       e["charge"], e["rule_pp"], e["model_pp"], e["cpu_permille"],
                       e["background_permille"], e["quota_permille"], e["ready_tasks"], e["frame_us"],
                       e["ram_free_kib"], e["ram_total_kib"], e["background_units"], e["frames"],
                       e["windows"], e["frame_windows"], e["mean_frame_us"], e["background_units_sum"],
                       e["quota_end_permille"], e["flags"], 0)
    return body + struct.pack("<I", zlib.crc32(body))


def decode(raw):
    """A record as a dict, or None when it is not a valid one."""
    if len(raw) != RECORD or struct.unpack_from("<I", raw, 60)[0] != zlib.crc32(raw[:60]):
        return None
    e = dict(zip(FIELDS, LAYOUT.unpack_from(raw)))
    ok_pp = {NO_PROPOSAL, -10, -5, 0, 5, 10}
    if (e["magic"] != MAGIC or e["format"] != FORMAT or e["feature_version"] != FEATURE_VERSION
            or e["reserved"] or e["charge"] > 2 or e["rule_pp"] not in ok_pp or e["model_pp"] not in ok_pp
            or e["number"] == 0 or e["windows"] > HORIZON or e["frame_windows"] > e["windows"]
            or e["flags"] & ~(PARTIAL | EXPLORED)):
        return None
    for k in ("magic", "format", "reserved"):
        del e[k]
    return e


def read_segments(source):
    """(records sorted by number, invalid count) from a directory or a disk image."""
    source = Path(source)
    with tempfile.TemporaryDirectory(prefix="kos-experience-") as tmp:
        folder = source
        if source.is_file():
            folder = Path(tmp)
            for s in range(SEGMENTS):
                name = f"exp{s:02d}.bin"
                subprocess.run(["mcopy", "-n", "-i", str(source), f"::/var/lib/cpuadapt/{name}", str(folder / name)],
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        records, invalid = [], 0
        for s in range(SEGMENTS):
            path = folder / f"exp{s:02d}.bin"
            if not path.exists():
                continue
            data = path.read_bytes()
            for o in range(0, len(data) - RECORD + 1, RECORD):
                e = decode(data[o:o + RECORD])
                if e is None:
                    invalid += 1
                else:
                    e["segment"] = s
                    records.append(e)
            if len(data) % RECORD:
                invalid += 1          # a cut halfway through a write
    records.sort(key=lambda e: e["number"])
    return records, invalid


def summary(records, invalid):
    boots = sorted({e["boot"] for e in records})
    numbers = [e["number"] for e in records]
    return {"records": len(records), "invalid": invalid, "boots": boots,
            "first": numbers[0] if numbers else None, "last": numbers[-1] if numbers else None,
            "unique_numbers": len(set(numbers)) == len(numbers),
            "complete_outcomes": sum(e["windows"] == HORIZON for e in records),
            "partial": sum(bool(e["flags"] & PARTIAL) for e in records),
            "explored": sum(bool(e["flags"] & EXPLORED) for e in records),
            "with_frames": sum(e["frame_us"] != NONE32 for e in records),
            "charge": {c: sum(e["charge"] == i for e in records) for i, c in enumerate(CHARGES)}}


def selftest():
    raw = encode(GOLDEN)
    assert raw.hex() == GOLDEN_HEX, raw.hex()
    e = decode(raw)
    assert e and all(e[k] == v for k, v in GOLDEN.items()), e
    for i in range(RECORD):
        bad = bytearray(raw)
        bad[i] ^= 0x10
        assert decode(bytes(bad)) is None, i
    assert decode(encode(dict(GOLDEN, rule_pp=3))) is None
    assert decode(encode(dict(GOLDEN, windows=HORIZON + 1))) is None
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        (d / "exp00.bin").write_bytes(b"".join(encode(dict(GOLDEN, number=n)) for n in (1, 2, 3)) + b"cut")
        (d / "exp01.bin").write_bytes(encode(dict(GOLDEN, number=4, boot=4, flags=PARTIAL, windows=2, frame_windows=1)))
        recs, invalid = read_segments(d)
        s = summary(recs, invalid)
        assert [r["number"] for r in recs] == [1, 2, 3, 4] and invalid == 1, s
        assert s["boots"] == [3, 4] and s["partial"] == 1 and s["complete_outcomes"] == 3, s
    print("cpu_experience.py selftest: ok")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="action", required=True)
    r = sub.add_parser("read")
    r.add_argument("source", type=Path)
    r.add_argument("--csv", type=Path)
    r.add_argument("--json", action="store_true", help="the summary as JSON")
    sub.add_parser("selftest")
    args = parser.parse_args()
    if args.action == "selftest":
        selftest()
        return
    records, invalid = read_segments(args.source)
    if args.csv:
        with args.csv.open("w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=[k for k in FIELDS if k not in ("magic", "format", "reserved")] + ["segment"])
            w.writeheader()
            w.writerows(records)
    s = summary(records, invalid)
    print(json.dumps(s) if args.json else
          f"records={s['records']} invalid={s['invalid']} boots={s['boots']} numbers={s['first']}..{s['last']} "
          f"unique={s['unique_numbers']} complete={s['complete_outcomes']} partial={s['partial']} "
          f"with_frames={s['with_frames']} charge={s['charge']}")


if __name__ == "__main__":
    main()
