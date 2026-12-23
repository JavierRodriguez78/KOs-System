#!/usr/bin/env python3
"""The applications menu in QEMU, with the real mouse and keyboard
(kernel/docs/desktop_apps.md): its search, log out with a program window
open, signing in again, and restart from its button.

The scratch disk gets one more entry, "Zeta shell" (a terminal, last in the
menu), so that a search that opens it shows the search chose it.

usage: start_menu_test.py ISO SEED [--shots DIR]
"""
import argparse
import json
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

W, H = 1280, 800                       # the default mode
TASKBAR = 22
APP_BUTTON = (38, H - 11)              # "A"
NEW_TERMINAL = (14, H - 11)            # "+"
# The menu (AppMenuComponent): title 18 + 2, search 30, padding 4, 32 per
# entry, the buttons' row 32; x 4, width 340, above the taskbar
MENU_W, ITEM_H = 340, 32
ZETA = "[Desktop Entry]\nName=Zeta shell\nComment=A test entry\nExec=builtin:terminal\nX-KOS-Priority=900\n"


def wait(check, what, seconds=30):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        time.sleep(0.25)
    raise RuntimeError(f"timed out: {what}")


def run(iso, seed, work, shots):
    image = work / "disk.img"
    shutil.copyfile(seed, image)
    (work / "zeta.desktop").write_text(ZETA)
    subprocess.run(["mcopy", "-o", "-i", str(image), str(work / "zeta.desktop"), "::/USR/SHARE/DESKTOP/"], check=True)
    apps = len(subprocess.run(["mdir", "-b", "-i", str(image), "::/USR/SHARE/DESKTOP/"], check=True,
                              capture_output=True, text=True).stdout.split())
    serial, qmp = work / "serial.log", work / "qmp.sock"
    cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "512", "-smp", "2", "-boot", "d", "-cdrom", str(iso),
           "-drive", f"file={image},format=raw,if=ide", "-display", "none", "-vga", "std", "-nic", "none",
           "-monitor", "none", "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off"]
    with subprocess.Popen(cmd, stderr=subprocess.DEVNULL) as vm:
        try:
            wait(qmp.exists, "QMP socket")
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(10)
                sock.connect(str(qmp))
                stream = sock.makefile("rwb")
                stream.readline()

                def q(name, **args):
                    stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                    stream.flush()
                    while True:
                        reply = json.loads(stream.readline())
                        if "error" in reply:
                            raise RuntimeError(reply["error"])
                        if "return" in reply:
                            return reply["return"]

                count = [0]

                def shot(label):
                    if shots:
                        count[0] += 1
                        q("screendump", filename=str(shots / f"{count[0]:02d}-{label}.png"), format="png")

                def click(x, y):
                    q("input-send-event", events=[{"type": "abs", "data": {"axis": a, "value": round(v * 32767 / (s - 1))}}
                                                  for a, v, s in (("x", x, W), ("y", y, H))])
                    time.sleep(0.15)
                    for down in (True, False):
                        q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
                        time.sleep(0.15)

                def key(k):
                    q("send-key", keys=[{"type": "qcode", "data": k}], **{"hold-time": 50})
                    time.sleep(0.2)

                def log():
                    return serial.read_text(errors="replace") if serial.exists() else ""

                def shells():
                    return log().count("Threaded shell created")

                def login():
                    before = shells()
                    for k in ("tab", *"root", "ret"):
                        key(k)
                    wait(lambda: shells() > before, "the desktop's shell after signing in", 60)
                    time.sleep(4)

                # Where the buttons are, for `apps` entries
                menu_h = 18 + 2 + 30 + 4 + apps * ITEM_H + 32
                client_y, client_h = H - TASKBAR - 4 - menu_h + 19, menu_h - 20
                button_y = client_y + client_h - 32 + 5 + 11
                button_w = (MENU_W - 2 - 8 - 12) // 3
                log_out = (9 + button_w // 2, button_y)
                restart = (9 + button_w + 6 + button_w // 2, button_y)

                def open_menu():
                    click(*APP_BUTTON)
                    time.sleep(1.5)

                q("qmp_capabilities")
                wait(lambda: "BOOT STAGE: Complete" in log(), "boot", 120)
                time.sleep(3)
                login()
                shot("desktop")

                # 1. A search with no match opens nothing; one that leaves
                # only the last entry opens it
                open_menu()
                shot("menu")
                before = shells()
                for k in ("z", "z", "q", "ret"):
                    key(k)
                time.sleep(2)
                if shells() != before:
                    raise RuntimeError("Enter opened something with no entry left")
                for k in ("backspace",) * 3 + tuple("zeta"):
                    key(k)
                shot("search")
                key("ret")
                wait(lambda: shells() > before, "the search opened Zeta shell")
                print("search: a search with no match opens nothing; 'zeta' + Enter opened the last entry", flush=True)

                # 2. Log out with a program window open (gfxdemo, in that terminal)
                time.sleep(3)
                for k in "gfxdemo":
                    key(k)
                key("ret")
                time.sleep(6)
                shot("gfxdemo")
                open_menu()
                click(*log_out)
                time.sleep(1)
                shot("log-out-confirm")
                key("ret")                       # "Confirm log out" is selected
                wait(lambda: "[WM] logged out" in log() or "log out cancelled" in log(), "log out", 30)
                if "log out cancelled" in log():
                    raise RuntimeError("log out was cancelled: a window did not close")
                time.sleep(2)
                shot("login")
                login()
                shot("desktop-again")
                print("log out: every window closed, gfxdemo's too; signed in again", flush=True)

                # 3. Restart from the menu, confirmed
                open_menu()
                click(*restart)
                time.sleep(1)
                shot("restart-confirm")
                key("ret")                       # "Confirm restart" is selected
                wait(lambda: "power: confirmed restart" in log(), "restart")
                print("restart: confirmed from the menu", flush=True)
                q("quit")
        except Exception:
            print(log()[-6000:] if serial.exists() else "(no serial log)")
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=10)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    p.add_argument("--shots", type=Path, help="save a screenshot of each step here")
    a = p.parse_args()
    shots = a.shots.resolve() if a.shots else None
    if shots:
        shots.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kos-start-menu-") as tmp:
        run(a.iso.resolve(strict=True), a.seed.resolve(strict=True), Path(tmp), shots)
    print("Start menu: PASS")


if __name__ == "__main__":
    main()
