#!/usr/bin/env python3
"""Verify the text and optional graphical IDE with a disposable disk."""
import os
import pathlib
import tempfile
import sys

sys.dont_write_bytecode = True
from text_ide_project_test import run_isolated

if __name__ == "__main__":
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--graphical"):
        raise SystemExit("usage: ring3_kcc_ide_test.py <iso> <seed> [--graphical]")
    iso, seed = [pathlib.Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    if len(sys.argv) == 4:
        from ide_project_wizard_test import run
        for cpus in ([int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)):
            with tempfile.TemporaryDirectory(prefix="kos-kcc-graphics-") as directory:
                run(iso, seed, pathlib.Path(directory), cpus, isolated=True)
            print(f"Ring 3 graphical KCC IDE: PASS ({cpus} vCPU, project tree, F5, F8, F9 and exit code)", flush=True)
        raise SystemExit(0)
    for cpus in ([int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)):
        with tempfile.TemporaryDirectory(prefix="kos-kcc-ide-") as directory:
            run_isolated(iso, seed, pathlib.Path(directory), cpus)
    print("Ring 3 KCC IDE: PASS (F5, F9, argv, exit code, diagnostics and artifact type)")
