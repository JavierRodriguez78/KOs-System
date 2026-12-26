#!/usr/bin/env python3
"""The clocks' time zone, detected at boot (kernel/docs/date_time.md).

Three graphical boots, the RTC at 2026-12-26 10:00 UTC:
- the host's zone handed over by QEMU (fw_cfg opt/kos/timezone=Asia/Tokyo),
  with no network card: the zone in force is Tokyo, from the host;
- a zone chosen in /etc/TIME.CFG (America/New_York) wins over the host's;
- a host zone the table does not have is said, and ignored (UTC, no network).
The country of the public address needs the Internet: --internet adds a boot
with QEMU's user network and no host zone, which must pick the country's zone.

usage: time_zone_detect_test.py ISO DISK.img [--internet]
"""
from pathlib import Path
import subprocess
import sys
import tempfile
sys.dont_write_bytecode = True
from shell_scrollback_test import run
from context_menu_test import wait


class Boot:
    display = "none"

    def __init__(self, name, host=None, chosen=None, network=False, expect=()):
        self.name, self.host, self.chosen, self.network, self.expect = name, host, chosen, network, expect

    def prepare(self, disk, temp):
        self.serial = temp / "serial.log"
        self.temp = temp
        if self.chosen:
            cfg = temp / "time.cfg"
            cfg.write_text(f"zone={self.chosen}\n")
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(cfg), "::/etc/TIME.CFG"], check=True)

    def qemu_args(self, _temp):
        args = ["-rtc", "base=2026-12-26T10:00:00,clock=vm"]
        if self.host:
            args += ["-fw_cfg", f"name=opt/kos/timezone,string={self.host}"]
        if self.network:
            args += ["-cpu", "max,rdseed=on,hypervisor=on", "-nic", "user,model=e1000"]
        return args

    def exercise(self, _shot, qmp, _type_text, _key):
        log = lambda: self.serial.read_text(errors="replace")
        for line in self.expect:
            try:
                wait(lambda: line in log(), line, 90)
            except RuntimeError as err:
                raise RuntimeError("\n".join(l for l in log().splitlines() if "zone" in l.lower())) from err
        qmp("screendump", filename=str(self.temp / f"{self.name}.ppm"))


def boot(iso, disk, scenario):
    with tempfile.TemporaryDirectory(prefix="kos-tz-") as vm:
        run(iso, disk, True, Path(vm), scenario=scenario)
    print(f"Time zone {scenario.name}: PASS", flush=True)


def main():
    iso, disk = (Path(p).resolve(strict=True) for p in sys.argv[1:3])
    boot(iso, disk, Boot("from the host", host="Asia/Tokyo", expect=("Time zone: the host's: Asia/Tokyo",)))
    boot(iso, disk, Boot("chosen", host="Asia/Tokyo", chosen="America/New_York",
                         expect=("Time zone: the host's: Asia/Tokyo", "Time zone: chosen in /etc/TIME.CFG: America/New_York")))
    boot(iso, disk, Boot("unknown host zone", host="Mars/Olympus_Mons",
                         expect=("Time zone: the host's is not in the table: Mars/Olympus_Mons",)))
    if "--internet" in sys.argv[3:]:
        boot(iso, disk, Boot("from the public address", network=True,
                             expect=("NetworkManager: public IP", "(the public address is in ")))


if __name__ == "__main__":
    main()
