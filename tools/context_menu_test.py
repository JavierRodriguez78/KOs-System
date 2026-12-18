#!/usr/bin/env python3
"""Exercise real QMP mouse clicks and visible menus in KOs, using a scratch copy."""
import argparse
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time

APP_MENU = bytes.fromhex("293950")
DESKTOP_MENU = bytes.fromhex("161c27")
NEW_SQUARE = bytes.fromhex("e668c9")
BORDER = (bytes.fromhex("20c040"), bytes.fromhex("606060"))


def picture(path):
    data = path.read_bytes()
    header = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\n", data)
    if not header:
        raise RuntimeError("Unexpected QEMU PPM format")
    w, h = map(int, header.groups())
    return w, h, data[header.end():]


def pixel(frame, x, y):
    w, h, data = frame
    if not (0 <= x < w and 0 <= y < h):
        return None
    start = (y * w + x) * 3
    return data[start:start + 3]


def demo(frame):
    w, h, data = frame
    for color in BORDER:
        pos = data.find(color * 320)
        while pos >= 0:
            x, y = (pos // 3) % w, pos // (3 * w)
            if pos % 3 == 0 and x + 319 < w and y + 199 < h:
                if all(pixel(frame, x, yy) == color for yy in (y + 3, y + 99, y + 199)):
                    return x, y
            pos = data.find(color * 320, pos + 1)
    return None


def wait(check, description, seconds=25):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = check()
        if value:
            return value
        time.sleep(0.18)
    raise RuntimeError(f"Timed out: {description}")


def run(iso, seed, work):
    image = work / "scratch.img"
    shutil.copyfile(seed, image)
    desktop = work / "context.desktop"
    desktop.write_text("[Desktop Entry]\nName=Context menu test\nExec=/bin/gfxdemo.elf\nX-KOS-Autostart=true\n")
    subprocess.run(["mcopy", "-o", "-i", str(image), str(desktop), "::/USR/SHARE/DESKTOP/"], check=True)
    ppm, serial, qmp = (work / name for name in ("frame.ppm", "serial.log", "qmp.sock"))
    cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", "1",
           "-boot", "d", "-cdrom", str(iso), "-drive", f"file={image},format=raw,if=ide",
           "-display", "none", "-nic", "none", "-monitor", "none",
           "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off"]
    with subprocess.Popen(cmd, stderr=subprocess.PIPE) as vm:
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

                    def send(events):
                        q("input-send-event", events=events)

                    def move(x, y, w, h):
                        send([{"type": "abs", "data": {"axis": axis, "value": round(pos * 32767 / (size - 1))}}
                              for axis, pos, size in (("x", x, w), ("y", y, h))])
                        time.sleep(0.12)

                    def button(name, down):
                        send([{"type": "btn", "data": {"button": name, "down": down}}])
                        time.sleep(0.12)

                    def click(name):
                        button(name, True)
                        button(name, False)

                    def key(name):
                        q("send-key", keys=[{"type": "qcode", "data": name}], **{"hold-time": 45})
                        time.sleep(0.16)

                    q("qmp_capabilities")
                    time.sleep(2.5)
                    for code in ("down", "down", "down", "ret"):
                        q("send-key", keys=[{"type": "qcode", "data": code}], **{"hold-time": 40})
                        time.sleep(0.15)
                    wait(lambda: serial.exists() and "BOOT STAGE: Complete" in serial.read_text(errors="replace"),
                         "kernel startup", 45)
                    for k in ("tab", *"root", "ret"):
                        key(k)
                    x, y = wait(lambda: demo(screen()), "gfxdemo window after login", 45)
                    w, h, _ = screen()
                    move(x + 24, y + 24, w, h)
                    click("right")
                    wait(lambda: pixel(screen(), x + 35, y + 30) == APP_MENU, "app menu drawn")
                    move(x + 42, y + 47, w, h)
                    click("left")
                    wait(lambda: pixel(screen(), x + 160, y + 100) == NEW_SQUARE, "app action changed color")
                    move(x + 24, y + 24, w, h)
                    click("right")
                    wait(lambda: pixel(screen(), x + 35, y + 30) == APP_MENU, "app menu reopened")
                    key("esc")
                    wait(lambda: (f := screen()) and demo(f) and pixel(f, x + 35, y + 30) != APP_MENU,
                         "Esc closes only the app menu")

                    print("Verified app action and Escape", flush=True)

                    # Maximize may cover the bottom of the work area.
                    # The 2-pixel top margin is outside widgets and windows.
                    corner = (w - 168 + 5, 2 + 5)
                    before = pixel(screen(), *corner)
                    assert before != DESKTOP_MENU, "desktop menu color must differ from background"
                    move(w - 3, 2, w, h)
                    click("right")
                    wait(lambda: pixel(screen(), *corner) == DESKTOP_MENU, "desktop menu at screen edge")
                    print("Verified edge-clamped desktop menu", flush=True)
                    key("esc")
                    wait(lambda: (f := screen()) and demo(f) and pixel(f, *corner) == before,
                         "desktop Esc does not close the app behind it")
                    existing_shells = serial.read_text(errors="replace").count("Threaded shell created")
                    move(w - 3, 2, w, h)
                    click("right")
                    wait(lambda: pixel(screen(), *corner) == DESKTOP_MENU, "desktop menu reopened")
                    move(w - 168 + 35, 2 + 11, w, h)
                    click("left")
                    wait(lambda: serial.read_text(errors="replace").count("Threaded shell created") > existing_shells,
                         "desktop Open Terminal action")
                    q("quit")
                    vm.wait(timeout=8)
        except Exception:
            if serial.exists():
                print(serial.read_text(errors="replace")[-8000:])
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("iso", type=Path)
    parser.add_argument("seed", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-menu-") as tmp:
        run(args.iso.resolve(strict=True), args.seed.resolve(strict=True), Path(tmp))
    print("Context menus: PASS (real mouse, app action, desktop clipping and Escape)")


if __name__ == "__main__":
    main()
