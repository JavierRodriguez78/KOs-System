#!/usr/bin/env python3
"""Opt-in cached compile; link always runs, preserving the original driver flags.

Only split the known, simple C/C++ host-test compile+link command form.
Unknown options, syntax-only, partial linking, LTO etc. remain unchanged.
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def launcher():
    exe = os.environ.get("KOS_CCACHE_EXECUTABLE")
    if not exe or not os.path.isfile(exe) or not os.access(exe, os.X_OK):
        return []
    if os.environ.get("KOS_CI_CCACHE") == "0" or os.environ.get("CCACHE_DISABLE") == "1":
        return []
    return [exe]


def compile_command(compiler, *args):
    return [*launcher(), compiler, *args]


def split_plan(args):
    """Return source indexes, non-source compile flags, and output index."""
    args = list(map(os.fspath, args))
    sources, flags, output = [], [], None
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == "-o":
            if output is not None or i + 1 == len(args):
                return None
            output = i + 1
            i += 2
            continue
        if arg in ("-I", "-D", "-U", "-include", "-isystem"):
            if i + 1 == len(args):
                return None
            flags.extend(args[i:i+2])
            i += 2
            continue
        if arg.startswith(("-I", "-D", "-U", "-std=", "-fsanitize=", "-fno-sanitize-recover=")) or arg in (
                "-O0", "-O1", "-O2", "-O3", "-Os", "-Og", "-g", "-Wall", "-Wextra",
                "-Werror", "-pedantic", "-w", "-fno-pie", "-no-pie", "-m32", "-m64"):
            flags.append(arg)
        elif arg.startswith("-l") and len(arg) > 2:
            pass  # library stays in original link position
        elif not arg.startswith("-") and Path(arg).suffix in (".c", ".cpp", ".cc", ".cxx"):
            sources.append(i)
        elif not arg.startswith("-") and Path(arg).suffix in (".o", ".a"):
            pass
        else:
            return None
        i += 1
    if not sources or output is None:
        return None
    return sources, flags, output


def host_compile(compiler, *args):
    args = list(map(os.fspath, args))
    plan = split_plan(args) if launcher() else None
    if plan is None:
        subprocess.run([compiler, *args], check=True)
        return
    sources, flags, _ = plan
    with tempfile.TemporaryDirectory(prefix="kos-host-objects-") as directory:
        link = args.copy()
        for index in sources:
            obj = str(Path(directory) / f"{index}.o")
            subprocess.run(compile_command(compiler, *flags, "-c", args[index], "-o", obj), check=True)
            link[index] = obj
        # The real compiler driver links on every invocation, even with 100% hits.
        subprocess.run([compiler, *link], check=True)


if __name__ == "__main__":
    try:
        host_compile(sys.argv[1], *sys.argv[2:])
    except subprocess.CalledProcessError as e:
        sys.exit(e.returncode if e.returncode >= 0 else 128 - e.returncode)
