#!/usr/bin/env python3
"""SMBIOS discovery (#328), decoding (#329) and firmware (#330) in QEMU.

Boots the normal ISO under SeaBIOS with both entry point types (32-bit "_SM_"
and 64-bit "_SM3_"), 128 MiB and 1 GiB of RAM,
1 and 4 vCPUs. SeaBIOS keeps a small table in the F segment; 4 KiB of OEM
strings (type 11) move it to the top of RAM, above the kernel's 64 MiB
identity map, so the copy goes through temporary read-only mappings. Each
boot must log a valid table with an end-of-table marker and still complete.

Decoding: QEMU's defaults, then types 1, 2 and 3 set with -smbios and three
memory devices injected as binary structures (-smbios file=): a DIMM, an
empty slot and soldered LPDDR4. The summary line must match, and no serial
number or asset tag may reach the log.

Firmware: SeaBIOS's own type 0 under the default (hypervisor) CPU; a type 0 that advertises UEFI on a BIOS
boot plus a CPUID hypervisor (the boot mode must stay BIOS); and a type 0
with no strings or extension bytes on a CPU without the hypervisor bit (no
metadata, and "no evidence" rather than "physical").

usage: hwinfo_smbios_test.py ISO
"""
import struct
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

LINE = re.compile(r"SMBIOS: (\d+)\.(\d+) \(BIOS, F0000-FFFFF scan, entry 0x([0-9a-f]+)\), "
                  r"table 0x([0-9a-f]+) (\d+) bytes, (\d+) structures(, no end-of-table)?")

OEM = [arg for _ in range(16) for arg in ("-smbios", "type=11,value=" + "K" * 250)]
CASES = (
    # entry point type, RAM MiB, vCPUs, extra QEMU args
    ("32", 128, 1, []),
    ("64", 128, 1, []),
    ("32", 1024, 4, []),
    ("64", 1024, 4, OEM),
    ("32", 1024, 1, OEM),
)


SUMMARY = re.compile(r"SMBIOS: system [^\n]*")
# Identifiers set in the decode case that must never reach the log, by field.
# A failure names the field only: the test must not log the value it guards.
PRIVATE_FIELDS = {
    "system serial": "KOSSERIAL-1",
    "board serial": "KOSBOARD-SN",
    "chassis serial": "KOSCHASSIS-SN",
    "asset tag": "KOSASSET",
    "memory serial": "KOSDIMM-SN",
}


def memory_device(handle: int, size_mb: int, form: int, kind: int, speed: int, strings) -> bytes:
    """A type 17 structure (SMBIOS 3.2 layout, 0x28 bytes)."""
    body = struct.pack("<HHHHHBBBBBHHBBBBBIHHHH",
                       0x1000, 0xFFFE, 64 if size_mb else 0xFFFF, 64 if size_mb else 0xFFFF,
                       size_mb, form, 0, 1, 2, kind, 0x80 if size_mb else 0, speed,
                       3 if size_mb else 0, 4 if size_mb else 0, 5 if size_mb else 0, 6 if size_mb else 0,
                       1 if size_mb else 0, 0, speed, 1200, 1200, 1200)
    head = struct.pack("<BBH", 17, 4 + len(body), handle)
    return head + body + b"".join(s.encode() + b"\0" for s in strings) + b"\0"


def decode_args(directory: Path):
    blobs = (
        memory_device(0x1100, 1024, 0x09, 0x1A, 3200, ("DIMM 0", "BANK 0", "Kingston", "KOSDIMM-SN", "KOSASSET", "KVR32N22S8/8")),
        memory_device(0x1101, 0, 0x09, 0x02, 0, ("DIMM 1", "BANK 1")),
        memory_device(0x1102, 2048, 0x0B, 0x1E, 4267, ("Soldered", "BANK 2", "Samsung", "00000000", "None", "K4U6E3S4AA")),
    )
    args = ["-smbios", "type=1,manufacturer=KOs Lab,product=Probe One,version=1.2,serial=KOSSERIAL-1,"
                       "uuid=00112233-4455-6677-8899-aabbccddeeff,sku=KOS-SKU,family=Probes",
            "-smbios", "type=2,manufacturer=KOs Boards,product=KB-1,version=r2,serial=KOSBOARD-SN,asset=KOSASSET",
            "-smbios", "type=3,manufacturer=KOs Cases,version=None,serial=KOSCHASSIS-SN,asset=KOSASSET"]
    for i, blob in enumerate(blobs):
        path = directory / f"type17-{i}.bin"
        path.write_bytes(blob)
        args += ["-smbios", f"file={path}"]
    return args


DECODE = (
    # extra args builder, expected summary
    (lambda _d: [], "SMBIOS: system QEMU / Standard PC (i440FX + PIIX, 1996); 0 board(s); chassis Other; "
                    "memory devices 1: 1 installed (0 soldered), 0 empty, 0 unknown, 256 MiB"),
    (decode_args, "SMBIOS: system KOs Lab / Probe One; 1 board(s); chassis Other; "
                  "memory devices 3: 2 installed (1 soldered), 1 empty, 0 unknown, 3072 MiB"),
)


FIRMWARE_LINE = re.compile(r"Firmware: [^\n]*")
BIOS_BOOT = "boot mode BIOS (Multiboot2, no EFI tags); Secure Boot not applicable"


def bare_type0(directory: Path):
    # SMBIOS 2.0 layout (0x12 bytes): every string index 0, no extension bytes.
    blob = struct.pack("<BBHBBHBBQ", 0, 0x12, 0x0000, 0, 0, 0xE800, 0, 0x0F, 0x08) + b"\0\0"
    path = directory / "type0.bin"
    path.write_bytes(blob)
    return ["-smbios", f"file={path}"]


FIRMWARE = (
    ("SeaBIOS defaults", lambda _d: [],
     re.compile(r"Firmware: SeaBIOS \S+ \(2014-04-01\); UEFI support not advertised; "
                + re.escape(BIOS_BOOT) + r"; virtual machine yes \(CPUID QEMU \(TCG\)\)$")),
    ("UEFI advertised on a BIOS boot, CPUID hypervisor",
     lambda _d: ["-smbios", "type=0,vendor=KOs Firmware,version=9.9,date=12/31/2026,uefi=on",
                 "-cpu", "max,hypervisor=on"],
     re.compile(re.escape("Firmware: KOs Firmware 9.9 (2026-12-31); UEFI support advertised; " + BIOS_BOOT
                          + "; virtual machine yes (CPUID QEMU (TCG), SMBIOS flag)") + "$")),
    ("no firmware metadata, no hypervisor bit", lambda d: bare_type0(d) + ["-cpu", "qemu32,hypervisor=off"],
     re.compile(re.escape("Firmware: not reported not reported (not reported); UEFI support not reported; "
                          + BIOS_BOOT + "; virtual machine no evidence") + "$")),
)


def boot(iso: Path, eps: str, mem: int, cpus: int, extra) -> str:
    with tempfile.TemporaryDirectory(prefix="kos-smbios-") as directory:
        serial = Path(directory) / "serial.log"
        cmd = ["qemu-system-i386", "-accel", "tcg", "-machine", f"pc,smbios-entry-point-type={eps}",
               "-m", str(mem), "-smp", str(cpus), "-boot", "d", "-cdrom", str(iso),
               "-display", "none", "-monitor", "none", "-serial", f"file:{serial}",
               "-nic", "none", "-no-reboot", *extra]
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
    for eps, mem, cpus, extra in CASES:
        log = boot(iso, eps, mem, cpus, extra)
        found = LINE.search(log)
        label = f"_SM{'3' if eps == '64' else ''}_ entry, {mem} MiB, {cpus} vCPU{', 4 KiB OEM strings' if extra else ''}"
        if not found or "BOOT STAGE: Complete" not in log:
            other = re.search(r"SMBIOS: [^\n]*", log)
            print(f"SMBIOS {label}: FAIL ({other.group(0) if other else 'no SMBIOS line'}"
                  f"{'' if 'BOOT STAGE: Complete' in log else ', boot did not complete'})")
            return 1
        major, length, structures = int(found[1]), int(found[5]), int(found[6])
        table = int(found[4], 16)
        if (eps == "64") != (major >= 3) or found[7] or not structures or not length:
            print(f"SMBIOS {label}: FAIL ({found[0]})")
            return 1
        if extra and (table < 64 << 20 or length < 4000):
            print(f"SMBIOS {label}: FAIL (expected a table above 64 MiB: {found[0]})")
            return 1
        print(f"SMBIOS {label}: PASS ({found[0][8:]}; table {'above' if table >= 64 << 20 else 'below'} 64 MiB)")
    for build, expected in DECODE:
        with tempfile.TemporaryDirectory(prefix="kos-smbios-blobs-") as directory:
            extra = build(Path(directory))
            log = boot(iso, "64", 256, 1, extra)
        found = SUMMARY.search(log)
        leaked = [field for field, value in PRIVATE_FIELDS.items() if value in log]
        label = "QEMU defaults" if not extra else "set types 1-3, injected DIMM/empty/soldered"
        if not found or found[0] != expected or leaked or "BOOT STAGE: Complete" not in log:
            print(f"SMBIOS decode, {label}: FAIL ({found[0] if found else 'no summary'}"
                  f"{'; in the log: ' + ', '.join(leaked) if leaked else ''})")
            return 1
        print(f"SMBIOS decode, {label}: PASS ({found[0][8:]})")
    for label, build, expected in FIRMWARE:
        with tempfile.TemporaryDirectory(prefix="kos-smbios-fw-") as directory:
            log = boot(iso, "32", 256, 1, build(Path(directory)))
        found = FIRMWARE_LINE.search(log)
        line = found[0].rstrip() if found else ""
        if not expected.match(line) or "BOOT STAGE: Complete" not in log:
            print(f"Firmware, {label}: FAIL ({line or 'no Firmware line'})")
            return 1
        print(f"Firmware, {label}: PASS ({line[10:]})")
    print("SMBIOS discovery, decoding and firmware in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
