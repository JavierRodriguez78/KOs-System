#!/usr/bin/env python3
"""Seal job-local APT archives, validate restored data, and check signed APT indexes.

The JSON manifest detects corruption and incompatible runners. It is not a
trust root: authenticate() checks package hashes against freshly refreshed,
authenticated APT metadata before reuse. No dpkg state or installed files
leave a runner.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys

ROOT = Path(__file__).resolve().parent
SOURCES = Path("/etc/apt/sources.list.d/ubuntu.sources")
NAME = re.compile(r"[A-Za-z0-9._+%:~\-]+\.deb\Z")
SHA = re.compile(r"[0-9a-f]{64}\Z")
PACKAGE = re.compile(r"[a-z0-9][a-z0-9+.-]*\Z")
ARCH = re.compile(r"[a-z0-9][a-z0-9-]*\Z")
MAX_FILES = 1024
MAX_BYTES = 2 * 1024**3
MANIFEST = "manifest.json"


def digest(path):
    hasher = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            hasher.update(chunk)
    return hasher.hexdigest()


def identity(profile, sources=SOURCES, env=None):
    if profile not in ("base", "tls"):
        raise ValueError("invalid profile")
    env = os.environ if env is None else env
    release = {}
    for line in Path("/etc/os-release").read_text().splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            if k in ("ID", "VERSION_ID", "VERSION_CODENAME"):
                release[k] = v.strip('"')
    arch = subprocess.check_output(["dpkg", "--print-architecture"], text=True).strip()
    image = {}
    for name in ("ImageOS", "ImageVersion"):
        value = env.get(name, "local")
        if not re.fullmatch(r"[A-Za-z0-9._-]{1,80}", value):
            raise ValueError("invalid runner image identity")
        image[name] = value
    return {"schema": 1, "profile": profile, "release": release,
            "architecture": arch, "runner_image": image, "source_sha256": digest(sources),
            "scripts": {name: digest(ROOT / name) for name in
                        ("ci_install_qemu_deps.sh", "ci_dependency_cache.py")}}


def key(ctx):
    return hashlib.sha256(json.dumps(ctx, sort_keys=True, separators=(",", ":")).encode()).hexdigest()


def regular(path):
    return stat.S_ISREG(path.lstat().st_mode)


def entries(directory, sealed=False):
    if directory.is_symlink() or not directory.is_dir():
        raise ValueError("not a real directory")
    result = []
    total = 0
    for p in sorted(directory.iterdir()):
        if not NAME.fullmatch(p.name):
            if sealed and p.name != MANIFEST:
                raise ValueError("unexpected cache member")
            continue
        if not regular(p):
            raise ValueError("nonregular archive")
        size = p.stat().st_size
        total += size
        result.append(p)
        if len(result) > MAX_FILES or total > MAX_BYTES or size == 0:
            raise ValueError("archive limit")
    return result


def metadata(path):
    fields = subprocess.check_output(
        ["dpkg-deb", "--show", "--showformat=${Package}\t${Version}\t${Architecture}", str(path)],
        text=True, stderr=subprocess.DEVNULL).split("\t")
    if len(fields) != 3:
        raise ValueError("invalid package metadata")
    pkg, version, arch = fields
    if not PACKAGE.fullmatch(pkg) or not ARCH.fullmatch(arch) or not re.fullmatch(r"[0-9A-Za-z.+:~\-]{1,160}", version):
        raise ValueError("invalid metadata")
    return pkg, version, arch


def record(path):
    pkg, version, arch = metadata(path)
    return {"filename": path.name, "package": pkg, "version": version,
            "architecture": arch, "size": path.stat().st_size, "sha256": digest(path)}


def empty_destination(dest):
    if dest.exists() and (dest.is_symlink() or not dest.is_dir() or any(dest.iterdir())):
        raise ValueError("destination must be empty")
    dest.mkdir(parents=True, exist_ok=True)


def seal(archives, dest, ctx):
    empty_destination(dest)
    records = []
    for path in entries(archives):
        target = dest / path.name
        shutil.copyfile(path, target)
        records.append(record(target))
    (dest / MANIFEST).write_text(json.dumps({"identity": ctx, "archives": records},
                                             sort_keys=True, indent=2) + "\n")
    print(f"KOS_DEP_CACHE seal count={len(records)} bytes={sum(r['size'] for r in records)}")


def materialize(source, dest, ctx):
    empty_destination(dest)
    if not source.exists():
        print("KOS_DEP_CACHE miss count=0 bytes=0")
        return False
    try:
        paths = entries(source, sealed=True)
        manifest = source / MANIFEST
        if not regular(manifest) or manifest.stat().st_size > 1024 * 1024:
            raise ValueError("manifest bounds")
        actual = json.loads(manifest.read_text())
        if set(actual) != {"identity", "archives"} or actual["identity"] != ctx:
            raise ValueError("identity mismatch")
        if not isinstance(actual["archives"], list) or len(actual["archives"]) != len(paths):
            raise ValueError("manifest count")
        # Validate all members before copying any; no partial restoration.
        for path, expected in zip(paths, actual["archives"]):
            if record(path) != expected:
                raise ValueError("archive mismatch")
    except (OSError, ValueError, TypeError, KeyError, subprocess.SubprocessError):
        print("KOS_DEP_CACHE rejected count=0 bytes=0")
        return False
    for path in paths:
        shutil.copyfile(path, dest / path.name)
    print(f"KOS_DEP_CACHE hit count={len(paths)} bytes={sum(p.stat().st_size for p in paths)}")
    return True


def parse_index(text):
    """Only records that include a repository archive and its SHA-256."""
    result = set()
    for para in text.split("\n\n"):
        fields = {}
        for line in para.splitlines():
            if line and not line[0].isspace() and ": " in line:
                k, v = line.split(": ", 1)
                fields[k] = v
        try:
            if not fields["Filename"] or not SHA.fullmatch(fields["SHA256"]):
                continue
            result.add((fields["Package"], fields["Version"], fields["Architecture"],
                        int(fields["Size"]), fields["SHA256"]))
        except (KeyError, ValueError):
            continue
    return result


def signed_records(specs, source):
    signed = set()
    if specs:
        # APT may return nonzero for a package no longer in refreshed metadata.
        # Missing records are rejected, not trusted as installed-only metadata.
        p = subprocess.run(["apt-cache", "-o", f"Dir::Etc::sourcelist={source}",
                            "-o", "Dir::Etc::sourceparts=-", "show", *specs],
                           capture_output=True, text=True, env=dict(os.environ, LC_ALL="C"))
        signed = parse_index(p.stdout)
    return signed


def authenticate(directory, source, strict=False):
    paths = entries(directory)
    if not paths:
        return True
    candidates = {}
    for path in paths:
        try:
            candidates[path] = record(path)
        except (OSError, ValueError, subprocess.SubprocessError):
            candidates[path] = None
    specs = sorted({r["package"] + (":" + r["architecture"] if r["architecture"] != "all" else "")
                    for r in candidates.values() if r is not None})
    signed = signed_records(specs, source)
    rejected = []
    for path, r in candidates.items():
        if r is None or (r["package"], r["version"], r["architecture"], r["size"], r["sha256"]) not in signed:
            rejected.append(path)
    for path in rejected:
        path.unlink()
    print(f"KOS_DEP_AUTH accepted={len(paths)-len(rejected)} rejected={len(rejected)}")
    return not strict or not rejected


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("command", choices=("key", "seal", "restore", "authenticate"))
    parser.add_argument("--profile", default="base", choices=("base", "tls"))
    parser.add_argument("--source", type=Path, default=SOURCES)
    parser.add_argument("--archives", type=Path)
    parser.add_argument("--cache", type=Path)
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()
    if args.command == "authenticate":
        return 0 if authenticate(args.archives, args.source, args.strict) else 1
    ctx = identity(args.profile, args.source)
    if args.command == "key":
        print(key(ctx))
    elif args.command == "seal":
        seal(args.archives, args.cache, ctx)
    else:
        materialize(args.cache, args.archives, ctx)
    return 0


if __name__ == "__main__":
    sys.exit(main())
