#!/usr/bin/env python3
"""Build a static isolated i386 HTTP probe, no TLS or network runtime in libc."""
import os
from pathlib import Path
import subprocess
from ci_compile import compile_command
import sys
import tempfile
from browser_runtime_test import fix_header
sys.dont_write_bytecode=True
ROOT=Path(__file__).resolve().parents[1]
K=ROOT/"kernel"
def build(output):
    flags=["-m32","-march=i386","-Os","-std=gnu11","-ffreestanding","-fno-builtin",
           "-fno-pie","-fno-pic","-fno-stack-protector","-fno-asynchronous-unwind-tables",
           "-Wall","-Wextra","-Werror","-DKOS_HTTP_GUEST","-I",str(K/"include")]
    with tempfile.TemporaryDirectory(prefix="kos-http-build-") as d:
        objects=[]
        paths=[K/"user"/n for n in ("crt0.S","web_runtime.c","web_utf8.c","web_url.c","web_http.c","web_http_probe.c")]
        paths.append(K/"src/lib/libc/string.c")
        for p in paths:
            obj=Path(d)/(p.stem+".o")
            subprocess.run(compile_command(os.environ.get("CC","gcc"),*flags,"-c",p,"-o",obj),check=True)
            objects.append(obj)
        subprocess.run([os.environ.get("LD","ld"),"-m","elf_i386","-z","max-page-size=0x1000",
                        "--build-id=none","-T",K/"user/user_i386.ld","-o",output,*objects],check=True)
        if subprocess.check_output(["nm","-u",output]).strip():raise RuntimeError("unresolved ELF symbols")
        output.write_bytes(fix_header(output.read_bytes()))
        print(f"Protected HTTP ELF32: {output.stat().st_size} bytes",flush=True)
if __name__=="__main__":build(Path(sys.argv[1]).resolve())
