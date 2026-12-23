#!/usr/bin/env python3
"""Exercise New Project, cancellation, collision and the tree menu in a disposable QEMU guest."""
import argparse
import json
from pathlib import Path
import socket
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import picture, pixel, wait
import kos_keys

BAR = bytes.fromhex("1a2130")
PANEL = bytes.fromhex("0e131b")


def band(frame, color, width, lo=0, hi=None):
    """Locate a uniform row of the known width, away from the taskbar."""
    w, h, data = frame
    for y in range(lo, min(h - 30, hi or h)):
        row = data[y * w * 3:(y + 1) * w * 3]
        pos = row.find(color * width)
        if pos >= 0 and not pos % 3:
            return pos // 3, y
    return None


def host(*args):
    return subprocess.check_output(tuple(map(str, args)), stderr=subprocess.STDOUT)


def verify_project(image):
    folder = "::/home/mi proyecto"
    manifest = host("mtype", "-i", image, folder + "/project.kcc").decode()
    expected = "format=1\nname=mi proyecto\nauthor=xavi\nentry=main.c\noutput=demo.elf\nrun.cwd=.\n"
    if manifest != expected:
        raise RuntimeError(f"Unexpected manifest: {manifest!r}")
    code = host("mtype", "-i", image, folder + "/main.c")
    if b"int main(void)" not in code or b"Hello from KOs!" not in code:
        raise RuntimeError("Starter source was not written")
    if not host("mtype", "-i", image, folder + "/demo.elf").startswith(b"\x7fELF"):
        raise RuntimeError("The project did not build its configured executable")
    if host("mtype", "-i", image, "::/home/existing/main.c") != b"keep original\n":
        raise RuntimeError("Existing source was modified")
    listing = host("mdir", "-i", image, "::/home").decode().lower()
    if any(text in listing for text in ("cancelme", "kcct")):
        raise RuntimeError("Cancel or collision left a directory behind")
    host("fsck.fat", "-n", image)


def run(iso, seed, work, cpus=1, isolated=False, project_check=None, disk_cache="writethrough"):
    image = work / "wizard.img"
    shutil.copyfile(seed, image)
    desktop = work / "wiz.des"
    desktop.write_text("[Desktop Entry]\nName=IDE Wizard test\nExec=builtin:ide\nX-KOS-Autostart=true\n")
    host("mcopy", "-o", "-i", image, desktop, "::/USR/SHARE/DESKTOP/")
    host("mmd", "-i", image, "::/home/existing")
    existing = work / "original.c"
    existing.write_bytes(b"keep original\n")
    host("mcopy", "-i", image, existing, "::/home/existing/main.c")
    if project_check:
        project_check.prepare(image, work)
    if isolated and not project_check:
        from text_ide_project_test import prepare_isolated
        prepare_isolated(image, work)
        blocked = work / "deny.des"
        blocked.write_text("[Desktop Entry]\nName=Legacy launcher probe\nExec=/bin/echo.elf\nX-KOS-Autostart=true\n")
        host("mcopy", "-o", "-i", image, blocked, "::/USR/SHARE/DESKTOP/")
    qmp, ppm, serial = (work / f for f in ("qmp.sock", "screen.ppm", "serial.log"))

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with subprocess.Popen([
        "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
        "-boot", "d", "-cdrom", str(iso),
        "-drive", f"file={image},format=raw,if=ide,cache={disk_cache}",
        "-display", "none", "-nic", "none", "-monitor", "none",
        "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off",
    ]) as vm:
        try:
            wait(qmp.exists, "QMP socket")
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(8)
                sock.connect(str(qmp))
                with sock.makefile("rwb") as stream:
                    json.loads(stream.readline())

                    def q(name, **args):
                        stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                        stream.flush()
                        while True:
                            reply = json.loads(stream.readline())
                            if "error" in reply:
                                raise RuntimeError(reply["error"])
                            if "return" in reply:
                                return reply["return"]

                    def screen():
                        q("screendump", filename=str(ppm))
                        return picture(ppm)

                    def key(name):
                        q("send-key", keys=[{"type": "qcode", "data": name}], **{"hold-time": 40})
                        time.sleep(0.1)

                    def write(text):
                        for c in text:
                            q("send-key", keys=kos_keys.events(c), **{"hold-time": 40})
                            time.sleep(0.1)

                    def click(x, y, button="left"):
                        q("input-send-event", events=[
                            {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
                            {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}},
                        ])
                        time.sleep(0.14)
                        for down in (True, False):
                            q("input-send-event", events=[{"type": "btn", "data": {"button": button, "down": down}}])
                            time.sleep(0.14)

                    q("qmp_capabilities")
                    if not isolated:
                        time.sleep(2.5)
                        for code in ("down", "down", "down", "ret"):
                            q("send-key", keys=[{"type": "qcode", "data": code}], **{"hold-time": 40})
                            time.sleep(0.15)
                    wait(lambda: "BOOT STAGE: Complete" in log(), "kernel boot", 45)
                    for k in ("tab", *"root", "ret"):
                        key(k)
                    w, h, _ = screen()
                    ix, iy = wait(lambda: band(screen(), BAR, 798), "IDE toolbar", 40)

                    if project_check:
                        assert "Execution mode: PROTECTED" in log()
                        project_check.exercise(log, screen, q, key, write, click)
                    elif isolated:
                        assert "Execution mode: PROTECTED" in log()
                        wait(lambda: "[WM] protected mode: external launcher refused" in log(),
                             "legacy .desktop autostart refused", 15)
                        click(ix + 19, iy + 13)
                        wait(lambda: band(screen(), PANEL, 490, iy + 40, iy + 420),
                             "protected New Project dialog", 15)
                        write("protegido")
                        key("ret")
                        wait(lambda: "kcc-test: opened protegido" in log(), "protected project created", 25)
                        key("f5")
                        wait(lambda: "kcc-test: build ok" in log(), "protected wizard project builds", 30)

                        def open_isolated(project):
                            key("f3")
                            write(f"/home/users/0/{project}/" + ("project name.kcc" if project == "ring" else "project.kcc"))
                            key("ret")
                            wait(lambda: f"kcc-test: opened {project}" in log(), f"open {project}", 25)
                            wait(lambda: pixel(screen(), ix + 2, iy + 26) == BAR, "project tree shown")

                        open_isolated("bad")
                        key("f5")
                        wait(lambda: "kcc-test: build failed" in log(), "F5 bad build", 30)
                        key("f8")
                        wait(lambda: "kcc-test: diagnostic /home/users/0/bad/src/broken.h" in log(),
                             "F8 jumps to included file")
                        open_isolated("ring")
                        builds = log().count("kcc-test: build ok")
                        key("f5")
                        wait(lambda: log().count("kcc-test: build ok") > builds, "F5 isolated build", 30)
                        key("f9")
                        wait(lambda: "kcc-test: run exit 37" in log(), "F9 isolated execution", 30)
                        if not all(word in log() for word in ("ring3-hello", "argument ok")):
                            raise RuntimeError("Graphical terminal did not receive expected output")
                    else:
                        def wizard():
                            return band(screen(), PANEL, 490, iy + 40, iy + 420)

                        def open_new():
                            click(ix + 19, iy + 13)
                            return wait(wizard, "New Project dialog")

                        editor_x, editor_y = ix + 145, iy + 120
                        click(editor_x, editor_y, "right")
                        wait(lambda: pixel(screen(), editor_x + 7, editor_y + 5) == PANEL,
                             "editor contextual menu")
                        key("esc")
                        wait(lambda: pixel(screen(), editor_x + 7, editor_y + 5) != PANEL,
                             "editor menu dismissed")
                        dx, dy = open_new()
                        write("cancelme")
                        click(dx + 480, dy - 9)    # title-bar X does not create anything
                        wait(lambda: not wizard(), "dismissed dialog")
                        open_new()
                        write("existing")
                        key("ret")
                        wait(wizard, "collision leaves setup open")
                        key("esc")
                        wait(lambda: not wizard(), "escaped from collision")
                        open_new()
                        write("mi proyecto")
                        key("tab")
                        write("xavi")
                        key("tab")               # preserve /home
                        key("tab")
                        write("demo.elf")
                        key("ret")
                        wait(lambda: not wizard(), "project created")
                        # The project tree header uses the toolbar color on its
                        # first row. Open its menu on the root and run the project.
                        wait(lambda: pixel(screen(), ix + 2, iy + 26) == BAR, "project tree shown")
                        x, y = ix + 35, iy + 55
                        click(x, y, "right")
                        wait(lambda: pixel(screen(), x + 7, y + 5) == PANEL, "tree contextual menu")
                        shells = log().count("Threaded shell created")
                        click(x + 24, y + 4 * 22 + 10)
                        wait(lambda: log().count("Threaded shell created") > shells, "Run Project launched", 45)
                        time.sleep(1.0)
                    q("quit")
                    vm.wait(timeout=8)
        except Exception:
            print(log()[-6500:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)
    if project_check:
        project_check.verify(image)
    elif isolated:
        from text_ide_project_test import verify_isolated
        verify_isolated(image)
        folder = "::/home/users/0/protegido"
        manifest = host("mtype", "-i", image, folder + "/project.kcc")
        assert b"target=ring3" in manifest and b"output=main.uelf" in manifest
        assert host("mtype", "-i", image, folder + "/main.uelf").startswith(b"\x7fELF")
    else:
        verify_project(image)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("seed", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-ide-project-") as work:
        run(args.iso.resolve(strict=True), args.seed.resolve(strict=True), Path(work))
    print("IDE New Project: PASS (cancel, no overwrite, persistent scaffold and contextual Run)")


if __name__ == "__main__":
    main()
