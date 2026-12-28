#!/usr/bin/env python3
"""Read-only, host-side provenance check for the TU116 GSP reference.

This is not a GPU loader, signature verifier, or authorization to boot.
It does not acquire firmware, follow links, or write any file.
"""
import argparse
from contextlib import ExitStack
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import stat

VERSION = "570.144"
FIRMWARE_REVISION = "6569e83cfaab540272bc7ae4a28957a00e9f8d1a"
OPENRM_REVISION = "8ec351aeb96a93a4bb69ccc12a542bf8a8df2b6f"
NOUVEAU_REVISION = "7d0a66e4bb9081d75c82ec4957c50034cb0ea449"
CHUNK = 64 * 1024


@dataclass(frozen=True)
class Artifact:
    path: str
    size: int
    sha256: str


# From the GitLab repository files HEAD metadata at FIRMWARE_REVISION.
# Canonical paths, not the convenience TU116 -> TU102 aliases.
# This catalog is a provenance subset, not a complete boot bundle.
ARTIFACTS = (
    Artifact("nvidia/tu102/gsp/gsp-570.144.bin", 28542040,
             "3052aee2872182a14d8d7c069e3a14fe4642405894b24692c4aca4101dfb1809"),
    Artifact("nvidia/tu102/gsp/bootloader-570.144.bin", 4196,
             "12e987b636c2f00fa40f42fd95097515c0817b158119c584049a37faf38f8f96"),
    Artifact("nvidia/tu102/gsp/gen_bootloader-570.144.bin", 816,
             "b37776a511b4a00901e4e3ac568db917086d3bf439f85bc9b3e4adc7338a0aff"),
    Artifact("nvidia/tu116/gsp/booter_load-570.144.bin", 59016,
             "9bd01804b4b91d92904e7735b025e07a3c935bc6fb92e3833e85c297546025b9"),
    Artifact("nvidia/tu116/gsp/booter_unload-570.144.bin", 39048,
             "bf4a2b778722dde57850839bb9f7651ae29592ce85d6df4160d2d228ff430156"),
    Artifact("LICENSES/LICENCE.nvidia", 6212,
             "bc5225a57f49c5249dcf238e4ae6437811677a2a8a7f579c3d839e058653ee44"),
)


def check_artifact(root_fd, item):
    """Check only the named regular file, using bounded reads and no links."""
    try:
        # The catalog is internal; no paths or digests come from the input.
        parts = item.path.split("/")
        if any(part in ("", ".", "..") for part in parts):
            return "invalid_path"
        with ExitStack() as stack:
            parent = root_fd
            for part in parts[:-1]:
                parent = os.open(part, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW,
                                 dir_fd=parent)
                stack.callback(os.close, parent)
            name = parts[-1]
            before = os.stat(name, dir_fd=parent, follow_symlinks=False)
            if not stat.S_ISREG(before.st_mode):
                return "not_regular"
            if before.st_size != item.size:
                return "size_mismatch"
            fd = os.open(name, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK,
                         dir_fd=parent)
            stack.callback(os.close, fd)
            opened = os.fstat(fd)
            if (not stat.S_ISREG(opened.st_mode) or
                    (opened.st_dev, opened.st_ino) != (before.st_dev, before.st_ino)):
                return "changed"
            if opened.st_size != item.size:
                return "size_mismatch"
            digest = hashlib.sha256()
            remaining = item.size
            while remaining:
                data = os.read(fd, min(CHUNK, remaining))
                if not data:
                    return "size_mismatch"
                digest.update(data)
                remaining -= len(data)
            if os.read(fd, 1):
                return "size_mismatch"
            after = os.fstat(fd)
            if (after.st_size, after.st_mtime_ns, after.st_ctime_ns) != (
                    opened.st_size, opened.st_mtime_ns, opened.st_ctime_ns):
                return "changed"
            return "match" if digest.hexdigest() == item.sha256 else "digest_mismatch"
    except FileNotFoundError:
        return "missing"
    except OSError:
        return "unreadable_or_unsafe"


def report(root, artifacts=ARTIFACTS):
    # Host tool for the existing Linux/WSL workflow, never invoked by KOs.
    try:
        fd = os.open(root, os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW)
    except OSError:
        rows = [{"path": item.path, "status": "invalid_root"} for item in artifacts]
    else:
        try:
            rows = [{"path": item.path, "status": check_artifact(fd, item)}
                    for item in artifacts]
        finally:
            os.close(fd)
    return {
        "reference_version": VERSION,
        "firmware_revision": FIRMWARE_REVISION,
        "openrm_revision": OPENRM_REVISION,
        "nouveau_revision": NOUVEAU_REVISION,
        "catalog_matches": bool(rows) and all(row["status"] == "match" for row in rows),
        "signature_verified": False,
        "complete_boot_bundle": False,
        "boot_authorized": False,
        "files": rows,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path,
                        help="local, independently acquired canonical firmware files")
    result = report(parser.parse_args().directory)
    print(json.dumps(result, indent=2))
    # A zero exit only means bytes match the reference catalog.
    return 0 if result["catalog_matches"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
