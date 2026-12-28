#!/usr/bin/env python3
"""Compare supplied RGB frames against the host CPU oracle; never attest GPU execution."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import stat

WIDTH, HEIGHT = 200, 150
COUNT = WIDTH * HEIGHT
HEADER = b"P6\n200 150\n255\n"
BYTES = COUNT * 3
BACKGROUND = b"\x10\x18\x28"
FRAMES = ("triangle", "scene", "scene-alternate", "scene-recreated")
TOLERANCE, MAX_WRONG, MAX_MOVED = 3, 6, COUNT // 100


def read_frame(directory, name):
    """Fixed canonical P6, no alternate dimensions, trailers or special files."""
    path = Path(directory) / (name + ".ppm")
    flags = os.O_RDONLY | os.O_NONBLOCK | os.O_NOFOLLOW
    with os.fdopen(os.open(path, flags), "rb") as stream:
        info = os.fstat(stream.fileno())
        expected = len(HEADER) + BYTES
        if not stat.S_ISREG(info.st_mode) or info.st_size != expected:
            raise ValueError(f"{name}: not a fixed-size regular RGB frame")
        raw = stream.read(expected + 1)
        if len(raw) != expected or not raw.startswith(HEADER):
            raise ValueError(f"{name}: noncanonical P6 or incorrect length")
    return raw[len(HEADER):]


def near(a, b):
    return all(abs(x-y) <= TOLERANCE for x, y in zip(a, b))


def measure(a, b):
    same = moved = wrong = 0
    for i in range(COUNT):
        got, want = a[3*i:3*i+3], b[3*i:3*i+3]
        if got == want or near(got, want):
            same += 1
            continue
        x, y = i % WIDTH, i // WIDTH
        if any(near(got, b[3*(ny*WIDTH+nx):3*(ny*WIDTH+nx)+3])
               for ny in range(max(y-1, 0), min(y+2, HEIGHT))
               for nx in range(max(x-1, 0), min(x+2, WIDTH))):
            moved += 1
        else:
            wrong += 1
    return {"same": same, "moved": moved, "wrong": wrong}


def within(metrics):
    return metrics["moved"] <= MAX_MOVED and metrics["wrong"] <= MAX_WRONG


def foreground(frame):
    return sum(not near(frame[i:i+3], BACKGROUND) for i in range(0, BYTES, 3))


def validate_reference(ref):
    for name, frame in ref.items():
        drawn = foreground(frame)
        if not COUNT//8 < drawn < COUNT:
            raise ValueError(f"{name}: blank or invalid CPU reference")
    if ref["scene"] != ref["scene-recreated"]:
        raise ValueError("CPU context recreation is not deterministic")
    # Distinct geometry and a second angle prevent stale-frame acceptance.
    if within(measure(ref["triangle"], ref["scene"])) or \
       within(measure(ref["scene"], ref["scene-alternate"])):
        raise ValueError("CPU reference frames are not distinguishable")


def compare(reference, candidate):
    ref = {name: read_frame(reference, name) for name in FRAMES}
    validate_reference(ref)
    results = {}
    for name in FRAMES:
        pixels = read_frame(candidate, name)
        forward, reverse = measure(pixels, ref[name]), measure(ref[name], pixels)
        results[name] = {
            "candidate_to_cpu": forward, "cpu_to_candidate": reverse,
            "cpu_sha256": hashlib.sha256(ref[name]).hexdigest(),
            "candidate_sha256": hashlib.sha256(pixels).hexdigest(),
            "pass": within(forward) and within(reverse),
        }
    return {"pixel_match": all(r["pass"] for r in results.values()),
            "native_gpu_verified": False, "frames": results,
            "tolerance": {"rgb": TOLERANCE, "max_moved": MAX_MOVED, "max_wrong": MAX_WRONG}}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    args = parser.parse_args()
    try:
        result = compare(args.reference, args.candidate)
    except (OSError, ValueError) as error:
        print(json.dumps({"pixel_match": False, "native_gpu_verified": False, "error": str(error)}))
        return 2
    print(json.dumps(result, indent=2))
    return 0 if result["pixel_match"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
