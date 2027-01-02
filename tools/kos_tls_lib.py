#!/usr/bin/env python3
"""The bundled Mbed TLS as one freestanding i386 static library (#444,
kernel/docs/ipinfo-tls.md; the server profile: #619, kernel/docs/webserver-tls.md).

Checks the archive in kernel/vendor/mbedtls against its pinned SHA-256, unpacks
it into OUT_DIR and compiles the library's sources for KOs's protected user
space: no host libc, no libgcc, KOs's own declarations (kernel/user/tls_libc)
and its TLS configuration: the client profile (kernel/user/web_tls_config.h,
for ipinfo and the browser) or, with --profile server, the web server's
TLS 1.3 server profile (kernel/user/web_tls_server_config.h); both with
web_tls_psa_config.h. Each profile is its own library in its own OUT_DIR.
Writes OUT_DIR/libkostls.a, deterministic. Nothing is downloaded.

usage: kos_tls_lib.py ARCHIVE OUT_DIR [--profile client|server] [--cc CC] [--launcher CCACHE] [--jobs N]
       kos_tls_lib.py --print-flags OUT_DIR [--profile P] [--cc CC]   the flags
                                    for code that includes Mbed TLS, as a CMake list
       kos_tls_lib.py --check-elf ELF OUT_DIR   a linked program: ELF32 i386,
                                    nothing unresolved, within KOs's image limit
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
VERSION = "4.1.2"
SHA256 = "392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126"
SOURCES = ("library", "tf-psa-crypto/core", "tf-psa-crypto/drivers/builtin/src", "tf-psa-crypto/platform",
           "tf-psa-crypto/utilities", "tf-psa-crypto/extras", "tf-psa-crypto/dispatch")
INCLUDES = ("include", "tf-psa-crypto/include", "tf-psa-crypto/drivers/builtin/include", "tf-psa-crypto/core",
            "tf-psa-crypto/drivers/builtin/src", "library", "tf-psa-crypto/dispatch", "tf-psa-crypto/utilities",
            "tf-psa-crypto/extras", "tf-psa-crypto/platform")


CONFIGS = {"client": "web_tls_config.h", "server": "web_tls_server_config.h"}


def flags(cc, src, profile="client"):
    """The compiler flags for Mbed TLS and for the code that includes it"""
    gcc_include = subprocess.check_output([cc, "-print-file-name=include"], text=True).strip()
    out = ["-m32", "-march=i386", "-Os", "-std=c99", "-ffreestanding", "-fno-builtin", "-nostdinc",
           "-isystem", str(USER / "tls_libc"), "-isystem", gcc_include,
           "-fno-pie", "-fno-pic", "-fno-stack-protector", "-ffunction-sections", "-fdata-sections",
           "-fno-asynchronous-unwind-tables",
           # Not a Unix: no fork protection, getpid or gettimeofday
           "-U__linux__", "-U__linux", "-Ulinux", "-U__unix__", "-U__unix", "-Uunix", "-U__gnu_linux__",
           "-DMBEDTLS_TEST_SW_INET_PTON",
           f'-DMBEDTLS_USER_CONFIG_FILE="{USER / CONFIGS[profile]}"',
           f'-DTF_PSA_CRYPTO_USER_CONFIG_FILE="{USER / "web_tls_psa_config.h"}"']
    for d in INCLUDES:
        out += ["-I", str(src / d)]
    return out


IMAGE_MAX = 2 * 1024 * 1024              # KOS_KCC_USER_IMAGE_MAX (kos/user_syscall.h)


def check_elf(path):
    data = path.read_bytes()
    if data[:7] != b"\x7fELF\x01\x01\x01" or data[18:20] != b"\x03\x00":
        raise SystemExit(f"{path}: not an ELF32 i386 executable")
    if len(data) > IMAGE_MAX:
        raise SystemExit(f"{path}: {len(data)} bytes, over KOs's {IMAGE_MAX}")
    undefined = subprocess.check_output(["nm", "-u", str(path)], text=True).strip()
    if undefined:
        raise SystemExit(f"{path}: unresolved symbols:\n{undefined}")
    print(f"{path.name}: {len(data)} bytes, nothing unresolved")
    return 0


def unpack(archive, out):
    data = archive.read_bytes()
    if hashlib.sha256(data).hexdigest() != SHA256:
        raise SystemExit(f"{archive}: not the pinned Mbed TLS {VERSION} (SHA-256 mismatch)")
    src = out / f"mbedtls-{VERSION}"
    stamp = out / "unpacked.sha256"
    if stamp.exists() and stamp.read_text().strip() == SHA256 and src.is_dir():
        return src
    if src.exists():
        shutil.rmtree(src)
    with tarfile.open(archive) as tf:
        members = [m for m in tf.getmembers()
                   if m.name.startswith(f"mbedtls-{VERSION}/") and (m.isfile() or m.isdir())]
        tf.extractall(out, members=members, filter="data")
    stamp.write_text(SHA256 + "\n")
    return src


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("archive", type=Path, nargs="?")
    ap.add_argument("out", type=Path)
    ap.add_argument("--print-flags", action="store_true")
    ap.add_argument("--profile", choices=sorted(CONFIGS), default="client")
    ap.add_argument("--check-elf", type=Path, metavar="ELF")
    ap.add_argument("--cc", default=os.environ.get("CC", "gcc"))
    ap.add_argument("--launcher", default="", help="a compiler launcher, such as ccache")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    args = ap.parse_args()
    if args.check_elf:
        return check_elf(args.check_elf)
    if args.print_flags:
        print(";".join(flags(args.cc, args.out / f"mbedtls-{VERSION}", args.profile)))
        return 0
    if not args.archive:
        ap.error("ARCHIVE is needed")
    args.out.mkdir(parents=True, exist_ok=True)
    src = unpack(args.archive, args.out)
    objdir = args.out / "obj"
    objdir.mkdir(exist_ok=True)
    common = flags(args.cc, src, args.profile)
    files = sorted(f for d in SOURCES for f in (src / d).glob("*.c"))
    launcher = [args.launcher] if args.launcher else []

    def compile_one(f):
        obj = objdir / (str(f.relative_to(src)).replace("/", "_")[:-2] + ".o")
        r = subprocess.run([*launcher, args.cc, *common, "-c", str(f), "-o", str(obj)],
                           capture_output=True, text=True)
        if r.returncode:
            raise RuntimeError(f"{f.relative_to(src)}:\n{r.stderr}")
        return obj

    with ThreadPoolExecutor(args.jobs) as pool:
        objects = list(pool.map(compile_one, files))
    lib = args.out / "libkostls.a"
    tmp = args.out / "libkostls.a.tmp"
    tmp.unlink(missing_ok=True)
    subprocess.run(["ar", "rcsD", str(tmp), *map(str, objects)], check=True)
    os.replace(tmp, lib)
    (args.out / "flags.txt").write_text("\n".join(common) + "\n")
    print(f"Mbed TLS {VERSION} ({args.profile}): {len(objects)} sources, {lib.stat().st_size} bytes in {lib.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
