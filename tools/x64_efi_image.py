#!/usr/bin/env python3
"""Builds the x86-64 UEFI disk image (#382): GPT, one EFI system partition,
and with --data-dir the session's data partition (#389).

  disk image (GPT, 512-byte sectors, 1 MiB aligned)
    partition 1: EFI system partition, FAT32, label KOS-ESP
      /EFI/BOOT/BOOTX64.EFI   GRUB x86_64-efi (grub-mkimage), the firmware's
                              removable-media default path: no NVRAM entry
      /EFI/BOOT/grub.cfg      menu: multiboot2 the kernel (+ modules)
      /EFI/KOS/kos-x86_64.elf the same Multiboot2 ELF64 the BIOS ISO boots
    partition 2 (--data-dir): KOs data partition, FAT32, label KOS64DATA,
      type GUID 4B4F5336-3634-4441-5441-4B4F53363464, name "KOS64DATA":
      the tree of --data-dir (/bin with the ELF64 programs, /home, /tmp).
      The kernel writes only inside this partition, programs only below
      /home and /tmp (kernel/docs/x86_64-apps.md).

GRUB, not a loader of our own: it already speaks Multiboot2, so the kernel
has one entry for BIOS and UEFI. GRUB reads the firmware memory map, ends
Boot Services and passes the final map (tag 6, plus the EFI map, tag 17),
the ACPI RSDP (tags 14/15) and the GOP framebuffer (tag 8); the EFI system
table (tag 12) is the firmware signal of #330.

Reproducible: the same inputs give the same bytes. Disk and partition GUIDs,
the FAT volume id and every timestamp are fixed (SOURCE_DATE_EPOCH, default
2026-01-01), and no tool here needs root (mkfs.fat, mtools; the GPT is written
by this script).

usage: x64_efi_image.py --kernel ELF --grub-dir DIR --config CFG --output IMG
                        [--module PATH[=NAME] ...] [--esp-mib N]
                        [--data-dir DIR [--data-mib N]]
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import uuid
import zlib
from pathlib import Path

sys.dont_write_bytecode = True

SECTOR = 512
ALIGN = 2048                       # 1 MiB in sectors
ESP_TYPE = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
DISK_GUID = uuid.UUID("4B4F5336-342D-4546-492D-4449534B0001")   # fixed: reproducible
ESP_GUID = uuid.UUID("4B4F5336-342D-4546-492D-455350000001")
DATA_TYPE = uuid.UUID("4B4F5336-3634-4441-5441-4B4F53363464")    # "KOS64DATAKOS64d"
DATA_GUID = uuid.UUID("4B4F5336-342D-4546-492D-444154410001")
FAT_VOLUME_ID = "4b4f5336"
DATA_VOLUME_ID = "4b4f5337"
ENTRIES, ENTRY_SIZE = 128, 128
ENTRY_SECTORS = ENTRIES * ENTRY_SIZE // SECTOR                     # 32
DEFAULT_EPOCH = 1767225600         # 2026-01-01T00:00:00Z

# GRUB's own config inside BOOTX64.EFI: find the ESP by the kernel's path,
# then read the real menu next to the image.
EARLY_CFG = """search --no-floppy --set=root --file /EFI/KOS/kos-x86_64.elf
set prefix=($root)/EFI/BOOT
configfile $prefix/grub.cfg
"""
GRUB_MODULES = ["part_gpt", "fat", "search", "search_fs_file", "configfile", "normal", "multiboot2",
                "serial", "terminal", "efi_gop", "video", "echo", "boot", "test"]


def run(*cmd, env=None):
    subprocess.run([str(c) for c in cmd], check=True, env=env,
                   stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)


def need(tool: str, package: str) -> str:
    path = shutil.which(tool)
    if not path:
        sys.exit(f"{tool} not found (Debian/Ubuntu: {package})")
    return path


def grub_image(grub_dir: Path, out: Path, work: Path) -> None:
    if not (grub_dir / "modinfo.sh").is_file() or not (grub_dir / "multiboot2.mod").is_file():
        sys.exit(f"{grub_dir}: no GRUB x86_64-efi modules (Debian/Ubuntu: grub-efi-amd64-bin)")
    early = work / "early.cfg"
    early.write_text(EARLY_CFG)
    run(need("grub-mkimage", "grub-common"), "-d", grub_dir, "-O", "x86_64-efi", "-o", out,
        "-c", early, "-p", "/EFI/BOOT", *GRUB_MODULES)


def fat_partition(path: Path, mib: int, files: dict, epoch: int, label: str = "KOS-ESP",
                  volume_id: str = FAT_VOLUME_ID, empty_dirs=()) -> None:
    """FAT32 with 512-byte clusters; files maps '/EFI/BOOT/X' -> host path."""
    env = dict(os.environ, SOURCE_DATE_EPOCH=str(epoch), MTOOLS_SKIP_CHECK="1", TZ="UTC")
    run(need("mkfs.fat", "dosfstools"), "-C", "--invariant", "-F", "32", "-S", str(SECTOR), "-s", "1",
        "-n", label, "-i", volume_id, path, str(mib * 1024), env=env)
    dirs = sorted(({str(Path(p).parent) for p in files} | set(empty_dirs)) - {"/"},
                  key=lambda d: (d.count("/"), d))
    made = set()
    for d in dirs:
        parts = Path(d).parts[1:]
        for i in range(1, len(parts) + 1):
            sub = "/" + "/".join(parts[:i])
            if sub not in made:
                run(need("mmd", "mtools"), "-i", path, "::" + sub, env=env)
                made.add(sub)
    for dest, src in sorted(files.items()):
        os.utime(src, (epoch, epoch))
        run(need("mcopy", "mtools"), "-m", "-i", path, src, "::" + dest, env=env)


def gpt_header(current: int, backup: int, first: int, last: int, entries_lba: int, entries_crc: int) -> bytes:
    def pack(crc: int) -> bytes:
        return struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x00010000, 92, crc, 0, current, backup,
                           first, last, DISK_GUID.bytes_le, entries_lba, ENTRIES, ENTRY_SIZE, entries_crc)
    head = pack(zlib.crc32(pack(0)))
    return head + bytes(SECTOR - len(head))


def disk_image(out: Path, esp: Path, data: Path = None) -> None:
    esp_sectors = esp.stat().st_size // SECTOR
    esp_first = ALIGN
    esp_last = esp_first + esp_sectors - 1
    data_sectors = data.stat().st_size // SECTOR if data else 0
    data_first = esp_last + 1 if data else 0          # esp_sectors is a whole number of MiB
    end = data_first + data_sectors if data else esp_first + esp_sectors
    total = end + ALIGN                                # 1 MiB tail: backup table + header fit
    last_usable = total - 1 - ENTRY_SECTORS - 1

    entry = struct.pack("<16s16sQQQ72s", ESP_TYPE.bytes_le, ESP_GUID.bytes_le, esp_first, esp_last,
                        1 << 0, "EFI system partition".encode("utf-16-le"))   # attribute: platform required
    if data:
        entry += struct.pack("<16s16sQQQ72s", DATA_TYPE.bytes_le, DATA_GUID.bytes_le, data_first,
                             data_first + data_sectors - 1, 0, "KOS64DATA".encode("utf-16-le"))
    table = entry + bytes(ENTRIES * ENTRY_SIZE - len(entry))
    crc = zlib.crc32(table)

    # Protective MBR: one 0xEE partition over the disk (capped at 32 bits)
    mbr = bytearray(SECTOR)
    size = min(total - 1, 0xFFFFFFFF)
    mbr[446:462] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff", 1, size)
    mbr[510:512] = b"\x55\xaa"

    with open(out, "wb") as f:
        f.write(mbr)
        f.write(gpt_header(1, total - 1, ALIGN, last_usable, 2, crc))
        f.write(table)
        f.seek(esp_first * SECTOR)
        with open(esp, "rb") as src:
            shutil.copyfileobj(src, f)
        if data:
            f.seek(data_first * SECTOR)
            with open(data, "rb") as src:
                shutil.copyfileobj(src, f)
        f.seek((total - 1 - ENTRY_SECTORS) * SECTOR)
        f.write(table)
        f.write(gpt_header(total - 1, 1, ALIGN, last_usable, total - 1 - ENTRY_SECTORS, crc))
        assert f.tell() == total * SECTOR


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--kernel", required=True, type=Path)
    ap.add_argument("--grub-dir", required=True, type=Path, help="GRUB x86_64-efi modules (/usr/lib/grub/x86_64-efi)")
    ap.add_argument("--config", required=True, type=Path, help="grub.cfg for /EFI/BOOT")
    ap.add_argument("--output", required=True, type=Path)
    ap.add_argument("--module", action="append", default=[], help="PATH[=NAME]: copied to /EFI/KOS/NAME")
    ap.add_argument("--esp-mib", type=int, default=64, help="ESP size (FAT32 needs at least 33 MiB here)")
    ap.add_argument("--data-dir", type=Path, help="a tree for the KOS64DATA partition (#389)")
    ap.add_argument("--data-mib", type=int, default=48, help="the data partition's size (at least 33 MiB)")
    args = ap.parse_args()
    if args.esp_mib < 33 or (args.data_dir and args.data_mib < 33):
        sys.exit("--esp-mib, --data-mib: FAT32 with 512-byte clusters needs at least 33 MiB")
    epoch = int(os.environ.get("SOURCE_DATE_EPOCH", DEFAULT_EPOCH))

    with tempfile.TemporaryDirectory(prefix="kos-efi-") as raw:
        work = Path(raw)
        efi = work / "BOOTX64.EFI"
        grub_image(args.grub_dir.resolve(), efi, work)
        files = {"/EFI/BOOT/BOOTX64.EFI": efi}
        for name, src in (("grub.cfg", args.config), ("kos-x86_64.elf", args.kernel)):
            copy = work / name
            shutil.copyfile(src, copy)
            files[("/EFI/BOOT/" if name == "grub.cfg" else "/EFI/KOS/") + name] = copy
        for spec in args.module:
            path, _, name = spec.partition("=")
            copy = work / f"mod-{len(files)}"
            shutil.copyfile(path, copy)
            files["/EFI/KOS/" + (name or Path(path).name)] = copy
        esp = work / "esp.img"
        fat_partition(esp, args.esp_mib, files, epoch)
        data = None
        if args.data_dir:
            root = args.data_dir.resolve()
            tree = {}
            for n, p in enumerate(sorted(root.rglob("*"))):   # copies: their times are set to the epoch
                if p.is_file():
                    copy = work / f"data-{n}"
                    shutil.copyfile(p, copy)
                    tree["/" + str(p.relative_to(root))] = copy
            dirs = ["/" + str(p.relative_to(root)) for p in sorted(root.rglob("*")) if p.is_dir()]
            data = work / "data.img"
            fat_partition(data, args.data_mib, tree, epoch, "KOS64DATA", DATA_VOLUME_ID, dirs)
        tmp = args.output.with_name(args.output.name + ".tmp")
        disk_image(tmp, esp, data)
        tmp.replace(args.output)
    extra = f" + FAT32 KOS64DATA ({args.data_mib} MiB, {args.data_dir})" if args.data_dir else ""
    print(f"{args.output}: GPT + FAT32 ESP ({args.esp_mib} MiB){extra}, BOOTX64.EFI = GRUB x86_64-efi")
    return 0


if __name__ == "__main__":
    sys.exit(main())
