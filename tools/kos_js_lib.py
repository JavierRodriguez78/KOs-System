#!/usr/bin/env python3
"""The bundled QuickJS as one freestanding i386 static library (#162,
kernel/docs/browser-js.md).

Checks the archive in kernel/vendor/quickjs against its pinned SHA-256, unpacks
it into OUT_DIR and compiles the engine's core (no quickjs-libc: no files,
network, timers, workers or OS module) for KOs's protected user space, with
KOs's own C library (kernel/user/js_libc, js_runtime.c, js_math.c). Writes
OUT_DIR/libkosjs.a, deterministic. Nothing is downloaded.

usage: kos_js_lib.py ARCHIVE OUT_DIR [--cc CC] [--launcher CCACHE] [--jobs N]
       kos_js_lib.py --print-flags OUT_DIR [--cc CC]   the flags for code that
                                    includes quickjs.h, as a CMake list
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile

ROOT = Path(__file__).resolve().parents[1]
USER = ROOT / "kernel" / "user"
VERSION = "2026-06-04"
SHA256 = "b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a"
# The engine; quickjs-libc.c, qjs.c, qjsc.c and run-test262.c stay out
ENGINE = ("quickjs.c", "libregexp.c", "libunicode.c", "cutils.c", "dtoa.c")
RUNTIME = ("js_runtime.c", "js_math.c", "js_page.c")


def flags(cc, src):
    """The compiler flags for QuickJS and for the code that includes it"""
    gcc_include = subprocess.check_output([cc, "-print-file-name=include"], text=True).strip()
    return ["-m32", "-march=i386", "-O2", "-std=gnu11", "-ffreestanding", "-fno-builtin", "-nostdinc",
            "-isystem", str(USER / "js_libc"), "-isystem", gcc_include,
            "-fno-pie", "-fno-pic", "-fno-stack-protector", "-ffunction-sections", "-fdata-sections",
            "-fno-asynchronous-unwind-tables",
            # Not a Unix: no malloc.h, pthreads or Linux paths
            "-U__linux__", "-U__linux", "-Ulinux", "-U__unix__", "-U__unix", "-Uunix", "-U__gnu_linux__",
            f'-DCONFIG_VERSION="{VERSION}"',
            # quickjs.h as a system header: its own code is not held to KOs's warnings
            "-isystem", str(src), "-I", str(USER)]


def unpack(archive, out):
    data = archive.read_bytes()
    if hashlib.sha256(data).hexdigest() != SHA256:
        raise SystemExit(f"{archive}: not the pinned QuickJS {VERSION} (SHA-256 mismatch)")
    src = out / f"quickjs-{VERSION}"
    stamp = out / "unpacked.sha256"
    if stamp.exists() and stamp.read_text().strip() == SHA256 and src.is_dir():
        return src
    if src.exists():
        shutil.rmtree(src)
    with tarfile.open(archive) as tf:
        members = [m for m in tf.getmembers()
                   if m.name.startswith(f"quickjs-{VERSION}/") and (m.isfile() or m.isdir())]
        tf.extractall(out, members=members, filter="data")
    stamp.write_text(SHA256 + "\n")
    return src


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("archive", type=Path, nargs="?")
    ap.add_argument("out", type=Path)
    ap.add_argument("--print-flags", action="store_true")
    ap.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    ap.add_argument("--launcher", default="", help="a compiler launcher, such as ccache")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = ap.parse_args()
    if args.print_flags:
        print(";".join(flags(args.cc, args.out / f"quickjs-{VERSION}")))
        return 0
    if not args.archive:
        ap.error("ARCHIVE is needed")
    args.out.mkdir(parents=True, exist_ok=True)
    src = unpack(args.archive, args.out)
    objdir = args.out / "obj"
    objdir.mkdir(exist_ok=True)
    common = flags(args.cc, src)
    launcher = [args.launcher] if args.launcher else []
    # KOs's own files are held to its warnings; QuickJS is compiled as released
    own = ["-Wall", "-Wextra", "-Werror"]
    jobs = [(src / f, []) for f in ENGINE] + [(USER / f, own) for f in RUNTIME]

    def compile_one(job):
        f, extra = job
        obj = objdir / (f.stem + ".o")
        r = subprocess.run([*launcher, args.cc, *common, *extra, "-c", str(f), "-o", str(obj)],
                           capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"{f.name}:\n{r.stderr}")
        return obj

    with ThreadPoolExecutor(args.jobs) as pool:
        objects = list(pool.map(compile_one, jobs))
    lib = args.out / "libkosjs.a"
    tmp = args.out / "libkosjs.a.tmp"
    tmp.unlink(missing_ok=True)
    subprocess.run(["ar", "rcsD", str(tmp), *map(str, objects)], check=True)
    os.replace(tmp, lib)
    print(f"QuickJS {VERSION}: {len(objects)} sources, {lib.stat().st_size} bytes in {lib.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
