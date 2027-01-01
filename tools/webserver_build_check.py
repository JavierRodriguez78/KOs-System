#!/usr/bin/env python3
"""Build check for the web server engine (#614, kernel/docs/webserver-engine.md).

Compiles every kernel/user/webserver/*.c (configuration, engine, request,
router, exchange, static handler) with the flags of each Ring 3 profile
(i386 ELF32 and x86-64 ELF64), links them into one relocatable object per
profile and checks that:
  - the object has the expected ELF class and machine;
  - nothing outside the engine is referenced except the compiler's memory
    helpers (memcpy/memset/memmove/memcmp), so the engine makes no system
    calls and pulls in no UI, libc or platform code;
  - no software interrupt instruction (the KOs syscall gates) is inside.
The platform adapters in kernel/user/webserver/platform (the KOs sockets,
#615) build for both profiles too, linked with the engine: they reach the
system only through the function table their program gives them, so the
same rules hold for engine and adapters together.
Then, when the host can link 32-bit programs, it also runs the host tests as
a 32-bit binary; otherwise it says that this part was skipped.

Usage: webserver_build_check.py [--out DIR]
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "kernel" / "user" / "webserver"
TEST = ROOT / "kernel" / "tests" / "webserver" / "test_ws_engine.c"
SOURCES = sorted(p.name for p in SRC.glob("*.c"))   # every engine part: config, engine, request, router, exchange, static
PLATFORM = sorted("platform/" + p.name for p in (SRC / "platform").glob("*.c"))   # KOs sockets (#615)
ALLOWED = {"memcpy", "memset", "memmove", "memcmp"}

COMMON = ["-O2", "-std=gnu11", "-ffreestanding", "-fno-builtin", "-fno-pic", "-fno-pie",
          "-fno-stack-protector", "-fno-asynchronous-unwind-tables", "-Wall", "-Wextra", "-Werror",
          "-I", str(ROOT / "kernel" / "include")]
# Flags of kernel/cmake/CMakeLists.txt (i386 Ring 3 programs) and
# kernel/cmake/x86_64/CMakeLists.txt (KOS_X64_USER_CFLAGS).
PROFILES = {
    "i386-ring3": {"cflags": ["-m32", "-march=i386"] + COMMON, "ld": "elf_i386",
                   "elf_class": 1, "machine": 3},
    "x86_64-ring3": {"cflags": ["-m64", "-mno-red-zone", "-mgeneral-regs-only", "-nostdlib"] + COMMON,
                     "ld": "elf_x86_64", "elf_class": 2, "machine": 62},
}


def run(cmd, **kw):
    return subprocess.run(cmd, check=False, capture_output=True, text=True, **kw)


def elf_ident(path):
    data = Path(path).read_bytes()[:20]
    if data[:4] != b"\x7fELF":
        return None, None
    return data[4], int.from_bytes(data[18:20], "little")


def check_profile(name, prof, cc, out, sources=SOURCES, part="engine"):
    objs = []
    for src in sources:
        obj = out / f"{name}-{src[:-2].replace('/', '-')}.o"
        r = run([cc, *prof["cflags"], "-c", str(SRC / src), "-o", str(obj)])
        if r.returncode:
            return [f"{name}: {src} does not build:\n{r.stderr.strip()}"]
        objs.append(str(obj))
    merged = out / f"{name}-{part}.o"
    r = run(["ld", "-m", prof["ld"], "-r", "-o", str(merged), *objs])
    if r.returncode:
        return [f"{name}: partial link failed:\n{r.stderr.strip()}"]
    errors = []
    klass, machine = elf_ident(merged)
    if klass != prof["elf_class"] or machine != prof["machine"]:
        errors.append(f"{name}: wrong ELF class/machine {klass}/{machine}")
    r = run(["nm", "-u", str(merged)])
    undefined = sorted({line.split()[-1] for line in r.stdout.splitlines() if line.strip()})
    extra = [s for s in undefined if s not in ALLOWED]
    if r.returncode or extra:
        errors.append(f"{name}: {part} references outside symbols: {', '.join(extra) or r.stderr.strip()}")
    r = run(["objdump", "-d", str(merged)])
    traps = [l.strip() for l in r.stdout.splitlines() if re.search(r"\s(int|syscall|sysenter)\b", l)]
    if r.returncode or traps:
        errors.append(f"{name}: system call instructions inside the {part}: {traps[:3]}")
    if not errors:
        size = merged.stat().st_size
        print(f"{name} {part}: OK (ELF{32 if klass == 1 else 64}, {size} bytes, "
              f"external: {', '.join(undefined) or 'none'})")
    return errors


def host32_tests(cc, out):
    probe = out / "probe32.c"
    probe.write_text("#include <stdio.h>\nint main(void){return sizeof(void*)==4?0:1;}\n")
    if run([cc, "-m32", str(probe), "-o", str(out / "probe32")]).returncode:
        print("host 32-bit tests: skipped (this host cannot link 32-bit programs)")
        return []
    exe = out / "ws-test-32"
    r = run([cc, "-m32", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(SRC), str(TEST),
             *[str(SRC / s) for s in SOURCES], "-o", str(exe)])
    if r.returncode:
        return [f"host 32-bit tests do not build:\n{r.stderr.strip()}"]
    r = run([str(exe)])
    print(r.stdout.strip())
    return [] if r.returncode == 0 else [f"host 32-bit tests failed:\n{r.stdout}{r.stderr}"]


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--out", help="keep the objects in this directory")
    args = ap.parse_args()
    cc = os.environ.get("CC", "gcc")
    if not shutil.which(cc):
        print(f"compiler not found: {cc}", file=sys.stderr)
        return 2
    tmp = None
    if args.out:
        out = Path(args.out)
        out.mkdir(parents=True, exist_ok=True)
    else:
        tmp = tempfile.TemporaryDirectory(prefix="ws-check-")
        out = Path(tmp.name)
    errors = []
    for name, prof in PROFILES.items():
        errors += check_profile(name, prof, cc, out)
        if PLATFORM:
            errors += check_profile(name, prof, cc, out, SOURCES + PLATFORM, "engine+platform")
    errors += host32_tests(cc, out)
    for e in errors:
        print("FAIL " + e)
    print("webserver build check: " + ("FAIL" if errors else "PASS"))
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main())
