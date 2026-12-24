#!/usr/bin/env python3
"""Reuse only the exact pinned Mbed TLS and reviewed CA snapshot bytes."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import stat
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from ci_phase import begin, end
from web_tls_build import VERSION, SHA256
from web_ca_bundle import SOURCE_URL, SOURCE_SHA256

INPUTS = {
    "mbedtls": (f"mbedtls-{VERSION}.tar.bz2",
                f"https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-{VERSION}/mbedtls-{VERSION}.tar.bz2",
                SHA256, 16 * 1024**2),
    "mozilla-ca": ("cacert.pem", SOURCE_URL, SOURCE_SHA256, 1024**2),
}


def key(inputs=INPUTS):
    return hashlib.sha256(json.dumps(inputs, sort_keys=True).encode()).hexdigest()


def valid(path, expected, limit):
    try:
        # Never follow a symlink from a restored cache.
        if not stat.S_ISREG(path.lstat().st_mode) or not 0 < path.stat().st_size <= limit:
            return False
        return hashlib.sha256(path.read_bytes()).hexdigest() == expected
    except OSError:
        return False


def download(name, url, target, limit):
    start = begin("external_download", name)
    rc = 1
    try:
        subprocess.run(["curl", "--fail", "--location", "--silent", "--show-error",
                        "--proto", "=https", "--proto-redir", "=https",
                        "--connect-timeout", "10", "--max-time", "90",
                        "--retry", "2", "--retry-max-time", "120",
                        "--max-filesize", str(limit), "--output", str(target), url], check=True)
        rc = 0
    finally:
        end("external_download", name, start, rc)


def fetch(cache, output, inputs=INPUTS):
    if cache.is_symlink() or (cache.exists() and not cache.is_dir()):
        raise ValueError("invalid pinned cache directory")
    output.mkdir(parents=True, exist_ok=True)
    cache.parent.mkdir(parents=True, exist_ok=True)
    # Build a fresh sealed cache from only verified files, so extra restored
    # entries never get reused, delivered, or saved to main.
    with tempfile.TemporaryDirectory(prefix="kos-pinned-", dir=cache.parent) as temp:
        staging = Path(temp)
        for label, (filename, url, expected, limit) in inputs.items():
            previous = cache / filename
            target = staging / filename
            if valid(previous, expected, limit):
                shutil.copyfile(previous, target)
                outcome = "hit"
            else:
                outcome = "rejected" if previous.exists() or previous.is_symlink() else "miss"
                download(label, url, target, limit)
            if not valid(target, expected, limit):
                raise ValueError(f"{label} SHA-256 or size mismatch")
            n = target.stat().st_size
            print(f"KOS_PINNED_CACHE {label} {outcome} bytes={n}", flush=True)
            print(f"KOS_CI_BYTES {label} {n}", flush=True)
        # Deliver all files only after all inputs pass. Never write into a
        # restored path; replace individual outputs atomically.
        for filename, _, expected, limit in inputs.values():
            with tempfile.NamedTemporaryFile(dir=output, delete=False) as f:
                out = Path(f.name)
            try:
                shutil.copyfile(staging / filename, out)
                if not valid(out, expected, limit):
                    raise ValueError("output SHA-256 mismatch")
                out.replace(output / filename)
            finally:
                out.unlink(missing_ok=True)
        if cache.exists():
            # Cache path is an explicit runner-local directory; preserve the
            # old directory temporarily and clean only our temporary staging.
            old = staging / "old-cache"
            cache.rename(old)
        cache.mkdir()
        for filename, _, _, _ in inputs.values():
            (staging / filename).replace(cache / filename)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("command", choices=("key", "fetch"))
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    if args.command == "key":
        print(key())
    else:
        fetch(args.cache, args.output)


if __name__ == "__main__":
    main()
