#!/usr/bin/env python3
"""Read-only PCI forwarding evidence from an actual QEMU bridge and display."""
import os
import re
import sys
import tempfile
from pathlib import Path
from ring3_gpu_bin_test import Probe, run

class BridgeProbe(Probe):
    def __init__(self):
        super().__init__("text")

    def qemu_args(self, _):
        return ["-device", "pci-bridge,id=gpubus,chassis_nr=1",
                "-device", "secondary-vga,bus=gpubus",
                "-device", "pci-testdev,bus=gpubus"]

    def exercise(self, shot, qmp, type_text, key):
        super().exercise(shot, qmp, type_text, key)
        report = self.serial.read_text(errors="replace")
        assert "PCI route=root-unverified hops=0" in report, report
        assert re.search(r"PCI route=routed hops=1 BAR0-page=covered; not authority", report), report
        assert re.search(r"PCI route=routed hops=1 BAR0-page=covered; not authority\n"
                         r"gpuinfo: PCI DMA peers=shared-path functions=\d+ same-slot=\d+ same-bus=[1-9]\d* common-bridge=\d+ other-path=\d+ shared-master=\d+; ACS unverified; not isolation authority",report),report
        # Full boot inventory includes the injected type-1 header; the
        # fixture verifies that the new report is present without inferring extents.
        assert re.search(r"gpuinfo: PCI type1 resources BARs=\d+ ROMs=\d+ ROM-enabled=\d+ unresolved=\d+ BAR-hit=\d+ state=bounded; extents unknown; not authority",report),report
        print("PCI bridge fixture: root unverified, subordinate BAR0 page covered, shared peer path, ACS unverified PASS", flush=True)

if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts = [int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1, 4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with tempfile.TemporaryDirectory(prefix="kos-pci-bridge-") as work:
            run(iso, seed, False, Path(work), scenario=BridgeProbe())
        print(f"PCI bridge: PASS ({cpus} vCPU)", flush=True)
