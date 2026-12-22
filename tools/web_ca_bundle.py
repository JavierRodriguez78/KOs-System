#!/usr/bin/env python3
"""Convert a reviewed Mozilla/curl CA snapshot to bounded, deterministic KCA1.

No downloads and no guest trust mutations. The approved hash and revision
must be reviewed in the source release, not obtained from the input file.
"""
import argparse
import base64
import hashlib
import os
from pathlib import Path
import re
import struct
import tempfile

REVISION = "2026-12-03"
SOURCE_URL = f"https://curl.se/ca/cacert-{REVISION}.pem"
SOURCE_SHA256 = "e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12"
COUNT = 113
BUNDLE_SHA256 = "70b8cb7a8e4e6d8f6f5bb9f2c0681aad1580e33dc2f5ef0bdfda534c076ad19c"
MAX_BUNDLE = 256 * 1024
MAX_ROOT = 16384

def pack(certs):
    if not 0 < len(certs) <= 256:
        raise ValueError("invalid root count")
    if len(set(certs)) != len(certs):
        raise ValueError("duplicate root")
    if any(not 0 < len(c) <= MAX_ROOT for c in certs):
        raise ValueError("invalid root size")
    data = b"KCA1" + struct.pack("<I", len(certs))
    data += b"".join(struct.pack("<I", len(c)) + c for c in certs)
    if len(data) > MAX_BUNDLE:
        raise ValueError("bundle too large")
    return data

def convert(pem):
    if hashlib.sha256(pem).hexdigest() != SOURCE_SHA256:
        raise ValueError("CA snapshot not approved")
    blocks = re.findall(rb"-----BEGIN CERTIFICATE-----\r?\n([A-Za-z0-9+/=\r\n]+)-----END CERTIFICATE-----", pem)
    if len(blocks) != COUNT:
        raise ValueError("unexpected certificate count")
    certs = [base64.b64decode(re.sub(rb"\s+", b"", b), validate=True) for b in blocks]
    data=pack(certs)
    if hashlib.sha256(data).hexdigest()!=BUNDLE_SHA256:
        raise ValueError("converted CA bundle digest mismatch")
    return data

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("pem", type=Path)
    p.add_argument("output", type=Path)
    a = p.parse_args()
    data = convert(a.pem.read_bytes())
    # One complete new file, atomic replacement. Never progressively edit roots.
    with tempfile.NamedTemporaryFile(dir=a.output.parent, delete=False) as f:
        temp = Path(f.name)
        try:
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
            f.close()
            os.replace(temp, a.output)
        finally:
            temp.unlink(missing_ok=True)
    print(f"{REVISION}: {COUNT} roots; {len(data)} bytes; SHA256 {hashlib.sha256(data).hexdigest()}")

if __name__ == "__main__":
    main()
