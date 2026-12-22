#!/usr/bin/env python3
"""Test a private DNS fixture requiring explicitly authorized VM entropy."""
from pathlib import Path
import sys
import tempfile

from browser_entropy_test import authorized_iso
from ring3_runuser_test import run

if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_dns_seed_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-dns-seed-") as work:
        trusted = authorized_iso(iso, Path(work))
        for cpu in (1, 4):
            run(iso, seed, cpu, adapter=True, user_dns=True, dns_seed_mode="denied")
            run(trusted, seed, cpu, adapter=True, user_dns=True, dns_seed_mode="trusted")
            print(f"DNS seeded resolution: PASS ({cpu} vCPU, private fixture only)", flush=True)
