#!/usr/bin/env python3
"""Round-trip Faro through a disposable FAT32/MBR disk and the KOs IDE."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import socket
import stat
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from vfat_shell_test import host, until

REPO = Path(__file__).resolve().parents[1]
FARO = REPO / "disk/home/examples"
ROOT = "/Faro de edición"
ASSETS = "Recursos de juego"
ATLAS = "Textura de edición.bmp"
HEADER = ROOT + "/faro-src/game/Prueba de edición.h"
MANIFEST = ROOT + "/FARO.KCC"
MARK = ROOT + f"/{ASSETS}/Atlas validado.txt"
LEGACY_MARK = "/LEGACY/ATLAS.OK"
INITIAL = b'/* header */\n#include "../../../EXTERNO.H"\n'
FIRST = b"/* fixed */\n#define VFAT_PROBE_OK 1\n"
SECOND = b"/* saved after reboot */\n#define VFAT_PROBE_OK 2\n"
PROOF = b"FARO- OK"
SECTOR = 512
START = 2048
MIB = 1024 * 1024


def stage(tree):
    tree.mkdir()  # A fresh directory only; never overlay someone else's project.
    (tree / "BIN").mkdir()
    shutil.copyfile(REPO / "disk/bin/kcc.elf", tree / "BIN/KCC.ELF")
    (tree / "USR/SHARE/DESKTOP").mkdir(parents=True)
    (tree / "USR/SHARE/DESKTOP/IDE.DES").write_bytes(
        b"[Desktop Entry]\nName=IDE\nExec=builtin:ide\nX-KOS-Autostart=true\n")
    (tree / "KCCTEST.FLG").write_bytes(b"K")
    (tree / "EXTERNO.H").write_bytes(b"#define OUTSIDE_HEADER 1\n")

    def instrument(project, proof_file):
        run_c = project / "faro-src/app/run.c"
        text = run_c.read_text(encoding="utf-8")
        needle = "    rc=kos_gfx_present(win,&surface);"
        if needle not in text:
            raise RuntimeError("Update the probe to match Faro's first successful presentation")
        proof = f'''
    if (rc == KOS_GFX_OK) {{
        FILE* proof = fopen("{proof_file}", "w");
        if (proof) {{ fputs("FARO- OK", proof); fclose(proof); }}
        kos_gfx_close(win);
        return 0;
    }}
'''
        run_c.write_text(text.replace(needle, needle + proof, 1), encoding="utf-8")

    legacy = tree / "LEGACY"
    shutil.copytree(FARO / "faro-src", legacy / "faro-src")
    shutil.copyfile(FARO / "faro-art.bmp", legacy / "faro-art.bmp")
    (legacy / "FARO.KCC").write_bytes(b"format=1\nname=Faro legacy\nentry=FARO.C\noutput=FARO.ELF\nrun.cwd=.\n")
    shutil.copyfile(FARO / "faro.c", legacy / "FARO.C")
    instrument(legacy, "ATLAS.OK")

    project = tree / ROOT[1:]
    shutil.copytree(FARO / "faro-src", project / "faro-src")
    (project / ASSETS).mkdir()
    shutil.copyfile(FARO / "faro-art.bmp", project / ASSETS / ATLAS)
    manifest = f"format=1\nname=Faro VFAT\nentry=Inicio de Faro.c\noutput=Faro de bruma.elf\nrun.cwd={ASSETS}\ntree.dir=faro-src\nasset={ASSETS}/{ATLAS}\n"
    (project / "FARO.KCC").write_text(manifest, encoding="utf-8")
    (project / "Inicio de Faro.c").write_text(
        f'#include "faro-src/game/Prueba de edición.h"\n' + (FARO / "faro.c").read_text(encoding="utf-8"),
        encoding="utf-8",
    )
    (tree / HEADER[1:]).write_bytes(INITIAL)
    atlas_h = project / "faro-src/gfx/atlas.h"
    text = atlas_h.read_text(encoding="utf-8")
    if '"faro-art.bmp"' not in text:
        raise RuntimeError("Update the atlas fixture")
    atlas_h.write_text(text.replace('"faro-art.bmp"', f'"{ATLAS}"'), encoding="utf-8")
    instrument(project, "Atlas validado.txt")


def make_mbr_disk(tree, image):
    length = 128 * MIB
    mbr = bytearray(SECTOR)
    # One FAT32 LBA partition, starting at sector 2048 (common for Windows VHD).
    struct.pack_into("<B3sB3sII", mbr, 446, 0, bytes(3), 0x0C, bytes(3), START, length // SECTOR)
    mbr[510:512] = b"\x55\xaa"
    with image.open("xb") as file:
        file.truncate(START * SECTOR + length)
        file.write(mbr)
    host("mkfs.fat", "-F", "32", "-s", "1", "-n", "KOSVFAT", "-h", str(START),
         f"--offset={START}", image)
    spec, _, _ = partition(image)
    host("mcopy", "-s", "-i", spec, *sorted(tree.iterdir()), "::/")


def partition(image):
    if not stat.S_ISREG(image.lstat().st_mode):
        raise ValueError(f"Expected a regular raw test image: {image}")
    size = image.stat().st_size
    if not 32 * MIB < size <= 512 * MIB or size % SECTOR:
        raise ValueError("Expected a disposable sector-aligned raw disk (32–512 MiB)")
    with image.open("rb") as file:
        mbr = file.read(SECTOR)
    entry = mbr[446:462]
    if mbr[510:512] != b"\x55\xaa" or entry[4] not in (0x0B, 0x0C) or any(mbr[462:510]):
        raise ValueError("Expected exactly one FAT32 MBR partition (not a physical disk or GPT)")
    start, count = struct.unpack_from("<II", entry, 8)
    if start < 1 or count < 65536 or (start + count) * SECTOR > size:
        raise ValueError("Invalid FAT32 partition bounds")
    return f"{image}@@{start * SECTOR}", start * SECTOR, count * SECTOR


def boot(iso, image, work, pass_name, expected):
    serial = work / (pass_name + ".log")
    errors_path = work / (pass_name + ".stderr")
    qmp = work / (pass_name + ".sock")

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with errors_path.open("wb") as errors:
        with subprocess.Popen([
            "qemu-system-i386", "-boot", "d", "-m", "256", "-smp", "1",
            "-accel", "tcg", "-display", "none", "-nic", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off",
            "-cdrom", str(iso), "-drive", f"file={image},format=raw,if=ide,cache=writethrough",
        ], stderr=errors) as vm:
            try:
                until(qmp.exists, time.monotonic() + 10, "QMP socket")
                with socket.socket(socket.AF_UNIX) as sock:
                    sock.settimeout(8)
                    sock.connect(str(qmp))
                    with sock.makefile("rwb") as stream:
                        json.loads(stream.readline())

                        def cmd(name, **args):
                            stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                            stream.flush()
                            while True:
                                reply = json.loads(stream.readline())
                                if "error" in reply:
                                    raise RuntimeError(reply["error"])
                                if "return" in reply:
                                    return reply["return"]

                        cmd("qmp_capabilities")
                        # Faro still uses the trusted legacy compiler and runtime.
                        time.sleep(2.5)
                        for code in ("down", "down", "down", "ret"):
                            cmd("send-key", keys=[{"type": "qcode", "data": code}], **{"hold-time": 40})
                            time.sleep(0.15)
                        until(lambda: "Kernel: services started" in log(), time.monotonic() + 40, "boot")
                        time.sleep(0.9)
                        for key in ("tab", *"root", "ret"):
                            cmd("send-key", keys=[{"type": "qcode", "data": key}], **{"hold-time": 45})
                            time.sleep(0.12)
                        until(lambda: expected in log() or "vfat-kcc: FAIL" in log(),
                              time.monotonic() + 90, f"{pass_name} IDE/Faro assertions")
                        if expected not in log():
                            raise RuntimeError("The guest reported a Faro assertion failure")
                        cmd("quit")
                        vm.wait(timeout=8)
            except Exception:
                print(log()[-9000:])
                print(errors_path.read_text(errors="replace"))
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)


def alias(spec, path):
    parent, leaf = path.rsplit("/", 1)
    # mshortname in some mtools releases omits the extension separator
    # when the 8-byte basename is full. The directory alias has no extension.
    directory = host("mshortname", "-i", spec, "::" + parent).strip().decode("utf-8")
    listing = host("mdir", "-i", spec, "::" + parent + "/").decode("utf-8")
    rows = [line for line in listing.splitlines() if line.endswith("  " + leaf)]
    if not directory.startswith("::/") or len(rows) != 1:
        raise RuntimeError(f"Could not identify the unique short alias for {path}")
    base, extension = rows[0][:8].strip(), rows[0][9:12].strip()
    if not base:
        raise RuntimeError(f"Missing short basename for {path}")
    return directory.rstrip("/") + "/" + base + ("." + extension if extension else "")


def content(spec, path):
    return host("mtype", "-i", spec, "::" + path)


def verify_name(spec, path):
    if ("::" + path) not in host("mdir", "-b", "-i", spec, "::" + path).decode("utf-8").splitlines():
        raise RuntimeError(f"Long name lost or changed: {path}")


def check_partition(image, work):
    _, offset, remaining = partition(image)
    extracted = work / "check-volume.fat"
    with image.open("rb") as disk, extracted.open("xb") as view:
        disk.seek(offset)
        while remaining:
            block = disk.read(min(remaining, MIB))
            if not block:
                raise RuntimeError("Unexpected end of image while checking FAT32")
            view.write(block)
            remaining -= len(block)
    host("fsck.fat", "-n", extracted)


def digest(image):
    sha = hashlib.sha256()
    with image.open("rb") as stream:
        for chunk in iter(lambda: stream.read(MIB), b""):
            sha.update(chunk)
    return sha.hexdigest()


def run(iso, work, from_windows=None, result_dir=None):
    image = work / "faro-mbr.img"
    original_hash = None
    if from_windows:
        partition(from_windows)  # Reject links, devices and unrelated layouts before copying.
        original_hash = digest(from_windows)
        shutil.copyfile(from_windows, image)
    else:
        tree = work / "tree"
        stage(tree)
        make_mbr_disk(tree, image)
    spec, _, _ = partition(image)
    short = alias(spec, HEADER)
    if not short.startswith("::/") or short == "::" + HEADER:
        raise RuntimeError(f"Expected a real short alias for the accented file: {short}")
    if content(spec, HEADER) != INITIAL or host("mtype", "-i", spec, short) != INITIAL:
        raise RuntimeError("Unexpected or invalid initial header")
    verify_name(spec, HEADER)
    manifest_hash = hashlib.sha256(content(spec, MANIFEST)).hexdigest()
    legacy_hashes = {path: hashlib.sha256(content(spec, path)).hexdigest()
                     for path in ("/LEGACY/FARO.KCC", "/LEGACY/FARO.C", "/LEGACY/faro-art.bmp")}

    boot(iso, image, work, "initial", "vfat-kcc: PASS")
    if content(spec, HEADER) != FIRST or content(spec, MARK) != PROOF or content(spec, LEGACY_MARK) != PROOF:
        raise RuntimeError("First IDE save or either Faro atlas/presentation did not persist")
    if alias(spec, HEADER) != short or host("mtype", "-i", spec, short) != FIRST:
        raise RuntimeError("Short alias changed after first save")
    verify_name(spec, HEADER)

    marker = work / "KCCTEST.FLG"
    marker.write_bytes(b"R")
    host("mcopy", "-o", "-i", spec, marker, "::/KCCTEST.FLG")
    host("mdel", "-i", spec, "::" + MARK)
    boot(iso, image, work, "remount", "vfat-kcc-remount: PASS")
    if content(spec, HEADER) != SECOND or content(spec, MARK) != PROOF:
        raise RuntimeError("The second IDE save or new Faro launch did not persist")
    if alias(spec, HEADER) != short or host("mtype", "-i", spec, short) != SECOND:
        raise RuntimeError("Short alias changed after reboot")
    verify_name(spec, HEADER)
    if hashlib.sha256(content(spec, MANIFEST)).hexdigest() != manifest_hash:
        raise RuntimeError("Long-path manifest was changed")
    for path, before in legacy_hashes.items():
        if hashlib.sha256(content(spec, path)).hexdigest() != before:
            raise RuntimeError(f"Legacy source/resource changed: {path}")
    if original_hash and digest(from_windows) != original_hash:
        raise RuntimeError("The original Windows-produced image changed")
    check_partition(image, work)

    if result_dir:
        result_dir.mkdir()
        shutil.copyfile(image, result_dir / "faro-verified.img")
        for log in work.glob("*.log"):
            shutil.copyfile(log, result_dir / log.name)
        evidence = {"source": "supplied raw image (Windows provenance is external)" if from_windows else "Linux/mtools",
                    "alias": short, "header": HEADER, "proof": MARK, "final_header_sha256": hashlib.sha256(SECOND).hexdigest(),
                    "raw_sha256": digest(image), "initial_boot": "PASS", "remount": "PASS"}
        (result_dir / "results.json").write_text(json.dumps(evidence, ensure_ascii=False, indent=2) + "\n",
                                                encoding="utf-8")
    print("VFAT Faro: PASS (8.3 and VFAT F5/F9, two guest boots, exact names/bytes/alias, clean FAT32)", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path, nargs="?")
    parser.add_argument("--stage", type=Path, help="make a fresh fixture tree for copying from Windows")
    parser.add_argument("--windows-raw", type=Path, help="raw single-partition Windows export; read-only input")
    parser.add_argument("--result-dir", type=Path, help="new directory for verified raw image, logs and hashes")
    args = parser.parse_args()
    if args.stage:
        if args.iso or args.windows_raw or args.result_dir:
            parser.error("--stage is separate from running the emulator")
        stage(args.stage)
        return
    if not args.iso:
        parser.error("Provide a test ISO built with KOS_VFAT_READ_TEST=ON")
    if args.result_dir and (args.result_dir.exists() or args.result_dir.is_symlink()):
        parser.error("--result-dir must not exist")
    iso = args.iso.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="vfat-kcc-") as directory:
        run(iso, Path(directory), args.windows_raw, args.result_dir)


if __name__ == "__main__":
    main()
