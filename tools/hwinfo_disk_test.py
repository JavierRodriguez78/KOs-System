#!/usr/bin/env python3
"""Disk inventory through the available drivers, in QEMU (#332).

Three boots of the normal ISO from the IDE CD-ROM (ata1-master):
  1. two disks with test identifiers: A (the seed image, FAT32 on the whole
     disk, snapshot) and B (an MBR with three partitions, one past the end of
     the disk), plus AHCI, virtio-blk and NVMe controllers no driver reads.
     B is not mounted and must be byte-for-byte unchanged afterwards.
  2. one blank disk and no filesystem.
  3. no hard disk at all.
Every boot must complete; serial numbers must never reach the log.

usage: hwinfo_disk_test.py ISO SEED_IMAGE
"""
from pathlib import Path
import hashlib
import re
import struct
import subprocess
import sys
import tempfile
import time

SERIALS = ("KOSA0001", "KOSB0002", "KOSC0003", "KOSN0004", "KOSV0005")


def mbr_disk(path: Path, sectors: int) -> None:
    sector0 = bytearray(512)
    entries = ((0x80, 0x0C, 2048, 65536), (0x00, 0x83, 67584, 63488), (0x00, 0x07, 200000, 1000))
    for i, (flag, kind, start, count) in enumerate(entries):
        sector0[446 + 16 * i:446 + 16 * (i + 1)] = struct.pack("<B3sB3sII", flag, b"\xfe\xff\xff", kind,
                                                               b"\xfe\xff\xff", start, count)
    sector0[510:512] = b"\x55\xaa"
    with path.open("wb") as f:
        f.write(sector0)
        f.truncate(sectors * 512)


def ide(drive: str, path: Path, unit: int, model: str, serial: str, ver: str, snapshot: bool = False) -> list:
    snap = ",snapshot=on" if snapshot else ""
    return ["-drive", f"file={path},if=none,id={drive},format=raw{snap}",
            "-device", f"ide-hd,drive={drive},bus=ide.0,unit={unit},model={model},serial={serial},ver={ver}"]


def boot(iso: Path, extra: list, directory: Path) -> str:
    serial = directory / "serial.log"
    serial.unlink(missing_ok=True)
    cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "256", "-display", "none", "-monitor", "none",
           "-serial", f"file:{serial}", "-no-reboot", "-nic", "none", "-audiodev", "none,id=snd",
           "-drive", f"file={iso},if=none,id=cd,media=cdrom,format=raw,readonly=on",
           "-device", "ide-cd,drive=cd,bus=ide.1,unit=0", "-boot", "d", *extra]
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


def check(name: str, log: str, expect: list, absent: list = ()) -> bool:
    lines = [l for l in log.splitlines() if re.match(r"^(Disk|Volume|Storage) ", l) or l.startswith("Volume:")]
    problems = []
    if "BOOT STAGE: Complete" not in log:
        problems.append("boot did not complete")
    for pattern in expect:
        if not any(re.search(pattern, l) for l in lines):
            problems.append(f"no line matches {pattern!r}")
    for pattern in absent:
        if any(re.search(pattern, l) for l in lines):
            problems.append(f"unexpected line for {pattern!r}")
    leaked = [s for s in SERIALS if s in log]
    if leaked:
        problems.append(f"{len(leaked)} test serial number(s) in the log")
    if problems:
        print(f"disk inventory, {name}: FAIL ({'; '.join(problems)})")
        for l in lines:
            print(f"  {l}")
        return False
    print(f"disk inventory, {name}: PASS")
    for l in lines:
        print(f"  {l}")
    return True


def main() -> int:
    if len(sys.argv) != 3:
        print(__doc__)
        return 2
    iso, seed = (Path(p).resolve(strict=True) for p in sys.argv[1:3])
    ok = True
    with tempfile.TemporaryDirectory(prefix="kos-disk-") as tmp:
        d = Path(tmp)
        b = d / "b.img"
        mbr_disk(b, 131072)
        blank = d / "blank.img"
        blank.write_bytes(b"")
        with blank.open("r+b") as f:
            f.truncate(32 * 1024 * 1024)
        nvme = d / "nvme.img"
        nvme.write_bytes(bytes(1024 * 1024))
        vblk = d / "vblk.img"
        vblk.write_bytes(bytes(1024 * 1024))
        before = hashlib.sha256(b.read_bytes()).hexdigest()

        log = boot(iso, [*ide("a", seed, 0, "KOS-TEST-DISK-A", "KOSA0001", "1.2a", snapshot=True),
                         *ide("b", b, 1, "KOS-TEST-DISK-B", "KOSB0002", "9.8"),
                         "-device", "ahci,id=ahci",
                         "-drive", f"file={nvme},if=none,id=n,format=raw",
                         "-device", "nvme,drive=n,serial=KOSN0004",
                         "-drive", f"file={vblk},if=none,id=v,format=raw",
                         "-device", "virtio-blk-pci,drive=v,serial=KOSV0005"], d)
        ok &= check("two disks and unreached controllers", log, [
            r"^Disk ata0-master \(ATA PIO\): KOS-TEST-DISK-A, firmware 1\.2a, serial reported, 128\.0 MiB "
            r"\(262144 sectors of 512 B\), LBA48; no partition table, FAT volume on the whole disk$",
            r"^Disk ata0-slave \(ATA PIO\): KOS-TEST-DISK-B, firmware 9\.8, serial reported, 64\.0 MiB "
            r"\(131072 sectors of 512 B\), LBA48; MBR$",
            r"^Disk ata0-slave partition 1: FAT32 \(type 0c\), start 2048, 65536 sectors \(32\.0 MiB\), bootable$",
            r"^Disk ata0-slave partition 2: Linux \(type 83\), start 67584, 63488 sectors \(31\.0 MiB\)$",
            r"^Disk ata0-slave partition 3: NTFS/exFAT \(type 07\), start 200000, .*extends beyond the end of the disk$",
            r"^Disk ata1-master \(ATA PIO\): packet device \(ATAPI",
            r"^Volume: FAT32 on ata0-master \(whole disk\), mounted$",
            r"^Storage [0-9a-f:.]+ SATA controller \(AHCI\) \[8086:2922\]: no driver reads it",
            r"^Storage [0-9a-f:.]+ NVMe controller \[1b36:0010\]: no driver reads it",
            r"^Storage [0-9a-f:.]+ SCSI storage controller \[1af4:1001\]: no driver reads it",
        ], [r"ata1-slave"])
        after = hashlib.sha256(b.read_bytes()).hexdigest()
        if after != before:
            print("disk inventory: FAIL (the unmounted disk B was written)")
            ok = False
        else:
            print("disk inventory: unmounted disk B unchanged: PASS")

        log = boot(iso, ide("c", blank, 0, "KOS-TEST-DISK-C", "KOSC0003", "0.1"), d)
        ok &= check("blank disk, no filesystem", log, [
            r"^Disk ata0-master \(ATA PIO\): KOS-TEST-DISK-C, firmware 0\.1, serial reported, 32\.0 MiB .*; blank \(sector 0 all zero\)$",
            r"^Disk ata1-master \(ATA PIO\): packet device",
        ], [r"^Volume:", r"^Storage "])
        if any(blank.read_bytes()):
            print("disk inventory: FAIL (the blank disk was written)")
            ok = False

        log = boot(iso, [], d)
        ok &= check("no hard disk", log, [r"^Disk ata1-master \(ATA PIO\): packet device"],
                    [r"ata0-", r"^Volume:"])
    print("disk inventory in QEMU: " + ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
