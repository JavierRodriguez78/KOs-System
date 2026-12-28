#!/usr/bin/env python3
"""The protected demo must link the real syscall adapter, never the weak stub."""
import subprocess
import sys

lines = subprocess.check_output([sys.argv[1], sys.argv[2]], text=True).splitlines()
symbols = {line.split()[-1]: line.split()[-2] for line in lines if len(line.split()) >= 2}
assert symbols.get("g3d_system_device") == "T", symbols.get("g3d_system_device")
assert all(symbols.get(name) in ("t", "T") for name in
           ("user_query", "user_open", "user_draw", "user_present")), "protected adapter missing"
print("cube3d protected GPU adapter symbols: PASS")
