#!/usr/bin/env python3
"""PCI inventory of GPU, network and audio devices in QEMU (#331).

Boots the normal ISO with a mix of devices: some with a working driver
(e1000 with its link, intel-hda, virtio-gpu), one a scaffold driver only
recognises (rtl8139), and some without a driver (standard VGA, virtio-net,
AC'97, an AMD PCnet whose model has no name, and a DEC Tulip whose vendor
has none either). Each display, network and audio function must appear
exactly once with the expected driver, state, names or numeric IDs and
virtual-device evidence. Run with 1 and 4 vCPUs.

usage: hwinfo_pci_test.py ISO
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

DEVICES = [
    "-audiodev", "none,id=snd",
    "-nic", "user,model=e1000",
    "-netdev", "user,id=n2", "-device", "rtl8139,netdev=n2",
    "-device", "intel-hda", "-device", "hda-duplex,audiodev=snd",
    "-device", "virtio-gpu-pci",
    "-netdev", "user,id=n3", "-device", "virtio-net-pci,netdev=n3",
    "-device", "AC97,audiodev=snd",
    "-netdev", "user,id=n4", "-device", "pcnet,netdev=n4",
    "-netdev", "user,id=n5", "-device", "tulip,netdev=n5",
]

# (substring identifying the device, substrings its line must contain)
EXPECT = (
    ("[1234:1111]", ("display: QEMU Standard VGA (Bochs)", "; no driver;", "virtual (paravirtual device)")),
    ("[8086:100e]", ("network: Intel 82540EM Gigabit Ethernet", "subsystem 1af4:1100",
                     "driver e1000, active, link up", "virtual (emulated, hypervisor subsystem)")),
    ("[10ec:8139]", ("network: Realtek RTL8139 Fast Ethernet", "driver rtl8139, recognised, not operated, link unknown")),
    ("[8086:2668]", ("audio: Intel 82801FB HD Audio (ICH6)", "driver hda, active", "virtual (emulated")),
    ("[1af4:1050]", ("display: Red Hat (virtio) virtio GPU", "driver virtio-gpu, active", "virtual (paravirtual device)")),
    ("[1af4:1000]", ("network: Red Hat (virtio) virtio network (legacy)", "; no driver;", "virtual (paravirtual device)")),
    ("[8086:2415]", ("audio: Intel 82801AA AC'97 Audio", "; no driver;")),
    ("[1022:2000]", ("network: AMD [1022:2000]", "; no driver;")),
    ("[1011:0019]", ("network: unnamed device [1011:0019]", "; no driver;")),
)
LINE = re.compile(r"^PCI [0-9a-f]{2}:[0-9a-f]{2}\.[0-7] .*$", re.M)


def boot(iso: Path, cpus: int) -> str:
    with tempfile.TemporaryDirectory(prefix="kos-pci-") as directory:
        serial = Path(directory) / "serial.log"
        cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
               "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
               "-serial", f"file:{serial}", "-no-reboot", *DEVICES]
        with subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE) as vm:
            try:
                deadline = time.monotonic() + 120
                log = ""
                while time.monotonic() < deadline and vm.poll() is None:
                    log = serial.read_text(errors="replace") if serial.exists() else ""
                    if "BOOT STAGE: Complete" in log or "[panic]" in log:
                        break
                    time.sleep(0.5)
                return log
            finally:
                vm.kill()
                vm.wait()


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    iso = Path(sys.argv[1]).resolve(strict=True)
    for cpus in (1, 4):
        log = boot(iso, cpus)
        lines = LINE.findall(log)
        if "BOOT STAGE: Complete" not in log:
            print(f"PCI inventory ({cpus} vCPU): FAIL (boot did not complete)")
            return 1
        for ident, parts in EXPECT:
            hits = [line for line in lines if ident in line]
            if len(hits) != 1:
                print(f"PCI inventory ({cpus} vCPU): FAIL ({ident} listed {len(hits)} times)")
                return 1
            missing = [p for p in parts if p not in hits[0]]
            if missing:
                print(f"PCI inventory ({cpus} vCPU): FAIL ({hits[0]!r} lacks {missing})")
                return 1
        if len(lines) != len(EXPECT):
            extra = [line for line in lines if not any(i in line for i, _ in EXPECT)]
            print(f"PCI inventory ({cpus} vCPU): FAIL (unexpected functions: {extra})")
            return 1
        if any("physical" in line for line in lines):
            print(f"PCI inventory ({cpus} vCPU): FAIL (a device claimed physical)")
            return 1
        print(f"PCI inventory ({cpus} vCPU): PASS ({len(lines)} display/network/audio functions)")
        if cpus == 1:
            for line in lines:
                print(f"  {line}")
    print("PCI inventory in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
