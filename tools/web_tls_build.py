#!/usr/bin/env python3
"""Build a static i386 protected TLS probe from a pinned, verified upstream archive."""
import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
from ci_compile import compile_command
import tarfile
import tempfile

ROOT=Path(__file__).resolve().parents[1]
KERNEL=ROOT/"kernel"
VERSION="4.1.2"
SHA256="392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126"

def build(archive, output, sysroot=None):
    if hashlib.sha256(archive.read_bytes()).hexdigest()!=SHA256:
        raise RuntimeError("Mbed TLS archive SHA256 mismatch")
    cc=os.environ.get("CC","gcc")
    user=KERNEL/"user"
    with tempfile.TemporaryDirectory(prefix="kos-tls-build-") as d:
        work=Path(d)
        with tarfile.open(archive) as tf:
            tf.extractall(work,filter="data")
        src=work/f"mbedtls-{VERSION}"
        binary_dir=work/"build"
        flags=["-m32","-march=i386","-Os","-U__linux__","-U__linux","-Ulinux",
               "-U__unix__","-U__unix","-Uunix","-U_FORTIFY_SOURCE","-D_FORTIFY_SOURCE=0",
               "-DMBEDTLS_TEST_SW_INET_PTON","-ffreestanding","-fno-builtin",
               "-fno-pie","-fno-pic","-fno-stack-protector","-ffunction-sections",
               "-fdata-sections","-fno-asynchronous-unwind-tables"]
        if sysroot:
            flags+=["-isystem",str(sysroot/"usr/include/x86_64-linux-gnu"),
                    "-isystem","/usr/include/x86_64-linux-gnu"]
            gcc_root=list(sysroot.glob("usr/lib/gcc/x86_64-linux-gnu/*/32/libgcc.a"))
            if len(gcc_root)!=1: raise RuntimeError("expected one extracted i386 libgcc")
            libgcc=gcc_root[0]
        else:
            libgcc=Path(subprocess.check_output([cc,"-m32","-print-libgcc-file-name"],text=True).strip())
            if not libgcc.is_file(): raise RuntimeError("i386 libgcc not available")
        subprocess.run(["cmake","-S",src,"-B",binary_dir,"-DENABLE_PROGRAMS=OFF",
                        "-DENABLE_TESTING=OFF","-DCMAKE_BUILD_TYPE=MinSizeRel",
                        "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
                        f"-DCMAKE_C_COMPILER={cc}","-DCMAKE_C_FLAGS="+" ".join(flags),
                        f"-DMBEDTLS_USER_CONFIG_FILE={user/'web_tls_config.h'}",
                        f"-DTF_PSA_CRYPTO_USER_CONFIG_FILE={user/'web_tls_psa_config.h'}"],check=True)
        subprocess.run(["cmake","--build",binary_dir,"--parallel","4"],check=True)
        includes=["-I",str(KERNEL/"include"),"-I",str(user),"-I",str(src/"include"),
                  "-I",str(src/"tf-psa-crypto/include"),
                  "-I",str(src/"tf-psa-crypto/drivers/builtin/include"),
                  "-I",str(binary_dir/"tf-psa-crypto/include"),
                  f'-DMBEDTLS_USER_CONFIG_FILE="{user/"web_tls_config.h"}"',
                  f'-DTF_PSA_CRYPTO_USER_CONFIG_FILE="{user/"web_tls_psa_config.h"}"']
        sources=[user/x for x in ("crt0.S","web_tls.c","web_tls_probe.c","web_tls_entropy.c",
                                  "web_tls_libc.c","web_entropy.c","web_runtime.c","web_utc.c","web_utf8.c")]
        sources.append(KERNEL/"src/lib/libc/string.c")
        objects=[]
        for source in sources:
            obj=work/(source.stem+".o")
            subprocess.run(compile_command(cc,*flags,*includes,"-c",source,"-o",obj),check=True)
            objects.append(obj)
        subprocess.run([os.environ.get("LD","ld"),"-m","elf_i386","--gc-sections","-z",
                        "max-page-size=0x1000","--build-id=none","-T",user/"user_i386.ld",
                        "-o",output,*objects,"--start-group",
                        *(binary_dir/"library"/f"lib{name}.a" for name in ("mbedtls","mbedx509","tfpsacrypto")),
                        libgcc,"--end-group"],check=True)
        if subprocess.check_output(["nm","-u",output]).strip():
            raise RuntimeError("unresolved ELF symbols")
        subprocess.run(["strip","--strip-all",output],check=True)
        data=output.read_bytes()
        if (len(data)>256*1024 or data[:7]!=b"\x7fELF\x01\x01\x01" or
            struct.unpack_from("<HH",data,16)!=(2,3) or struct.unpack_from("<I",data,36)!=(0,)):
            raise RuntimeError("unexpected i386 ELF format or probe size")
        output.write_bytes(data[:36]+struct.pack("<I",0x4B4F5301)+data[40:])
        print(f"Static protected i386 TLS probe: {len(data)} bytes; no unresolved symbols",flush=True)

if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument("archive",type=Path);p.add_argument("output",type=Path)
    p.add_argument("--sysroot",type=Path,help="optional extracted i386 headers/libgcc; not linked to host libc")
    a=p.parse_args()
    build(a.archive.resolve(strict=True),a.output.resolve(),a.sysroot.resolve(strict=True) if a.sysroot else None)
