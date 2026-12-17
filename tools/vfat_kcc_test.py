#!/usr/bin/env python3
"""Boot a disposable KOs disk and run KCC's real IDE paths through Faro."""
import argparse
import json
from pathlib import Path
import shutil
import socket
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
HEADER = "Prueba de edición.h"


def prepare(work, image):
    with image.open("wb") as disk:
        disk.truncate(128 * 1024 * 1024)
    host("mkfs.fat", "-F", "32", "-s", "1", image)
    host("mmd", "-i", image, "::/BIN", "::/USR", "::/USR/SHARE", "::/USR/SHARE/DESKTOP", "::/LEGACY", "::" + ROOT)
    (work / "KCCTEST.FLG").write_bytes(b"K")
    (work / "ide.desktop").write_text("[Desktop Entry]\nName=IDE\nExec=builtin:ide\nX-KOS-Autostart=true\n")
    host("mcopy", "-i", image, work / "KCCTEST.FLG", "::/")
    host("mcopy", "-i", image, work / "ide.desktop", "::/USR/SHARE/DESKTOP/")
    host("mcopy", "-i", image, REPO / "disk/bin/kcc.elf", "::/BIN/KCC.ELF")
    legacy = work / "legacy"
    legacy.mkdir()
    (legacy / "FARO.KCC").write_text("format=1\nname=Faro legacy\nentry=FARO.C\noutput=FARO.ELF\nrun.cwd=.\n")
    (legacy / "FARO.C").write_text("int main(void) { return 0; }\n")
    host("mcopy", "-i", image, legacy / "FARO.KCC", legacy / "FARO.C", "::/LEGACY/")

    project = work / "project"
    project.mkdir()
    shutil.copytree(FARO / "faro-src", project / "faro-src")
    (project / ASSETS).mkdir()
    shutil.copyfile(FARO / "faro-art.bmp", project / ASSETS / ATLAS)
    manifest = f"format=1\nname=Faro VFAT\nentry=Inicio de Faro.c\noutput=Faro de bruma.elf\nrun.cwd={ASSETS}\ntree.dir=faro-src\nasset={ASSETS}/{ATLAS}\n"
    (project / "FARO.KCC").write_text(manifest, encoding="utf-8")
    (project / "Inicio de Faro.c").write_text(
        f'#include "faro-src/game/{HEADER}"\n' + (FARO / "faro.c").read_text(encoding="utf-8"), encoding="utf-8"
    )
    # A real, harmless header exists beyond the root. The first F5 must
    # reject it, and F8 must land on the offending include in this header.
    outside = work / "EXTERNO.H"
    outside.write_text("#define OUTSIDE_HEADER 1\n", encoding="utf-8")
    host("mcopy", "-i", image, outside, "::/")
    (project / "faro-src/game" / HEADER).write_text(
        '/* header */\n#include "../../../EXTERNO.H"\n', encoding="utf-8")
    atlas_h = project / "faro-src/gfx/atlas.h"
    text = atlas_h.read_text(encoding="utf-8")
    assert '"faro-art.bmp"' in text
    atlas_h.write_text(text.replace('"faro-art.bmp"', f'"{ATLAS}"'), encoding="utf-8")
    run_c = project / "faro-src/app/run.c"
    text = run_c.read_text(encoding="utf-8")
    needle = "    rc=kos_gfx_present(win,&surface);"
    assert needle in text
    proof = '''
    if (rc == KOS_GFX_OK) {
        FILE* proof = fopen("Atlas validado.txt", "w");
        if (proof) { fputs("FARO- OK", proof); fclose(proof); }
    }
'''
    run_c.write_text(text.replace(needle, needle + proof, 1), encoding="utf-8")
    for item in project.iterdir():
        host("mcopy", "-s", "-i", image, item, "::" + ROOT + "/")


def run(iso, work):
    image = work / "kcc.img"
    prepare(work, image)
    serial = work / "serial.log"
    qmp = work / "qmp.sock"
    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""
    with (work / "qemu.stderr").open("wb") as errors:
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
                        until(lambda: "Kernel: services started" in log(), time.monotonic() + 40, "boot")
                        time.sleep(0.9)
                        for key in ("tab", *"root", "ret"):
                            cmd("send-key", keys=[{"type": "qcode", "data": key}], **{"hold-time": 45})
                            time.sleep(0.12)
                        until(lambda: "vfat-kcc: " in log(), time.monotonic() + 65, "IDE/Faro assertions")
                        if "vfat-kcc: PASS" not in log():
                            raise RuntimeError("The guest reported a KCC failure")
                        cmd("quit")
                        vm.wait(timeout=8)
            except Exception:
                print(log()[-9000:])
                print((work / "qemu.stderr").read_text(errors="replace"))
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)
    if host("mtype", "-i", image, "::" + ROOT + f"/{ASSETS}/Atlas validado.txt") != b"FARO- OK":
        raise RuntimeError("Faro's present/atlas proof did not persist at run.cwd")
    host("fsck.fat", "-n", image)
    print("VFAT KCC: PASS (8.3 F5; VFAT tree, F8, F5, F9 and local Faro atlas)", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    args = parser.parse_args()
    iso = args.iso.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="vfat-kcc-") as directory:
        run(iso, Path(directory))


if __name__ == "__main__":
    main()
