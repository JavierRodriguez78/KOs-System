#!/usr/bin/env python3
"""The keyboard's layout in QEMU (kernel/docs/keyboard.md).

1. Text mode, a fresh disk: the layout is ES. Every ASCII symbol is typed
   with the keys of a Spanish keyboard (tools/kos_keys.py) and read back
   from the VGA text screen.
2. The desktop: the taskbar's keyboard button shows ES; its menu changes it
   to US, which is saved to /ETC/KEYBOARD.CFG.
3. Text mode again on the same disk: the layout is US (from the file), and
   the same symbols typed with US keys come out the same.

usage: keyboard_layout_test.py ISO SEED
"""
import argparse
import json
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kos_keys  # noqa: E402

W, H = 1280, 800
SYMBOLS = "a-b/c=d'e;f[g]h\\i`j<k,l.@#|~{}_:?!\"$%&()*+^>Z9"
KEYBOARD_BUTTON = (W - 4 - 24, H - 11)


def wait(check, what, seconds=30):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        time.sleep(0.25)
    raise RuntimeError(f"timed out: {what}")


def boot(iso, disk, work, text_mode, steps):
    serial, qmp, dump = work / "serial.log", work / "qmp.sock", work / "screen"
    for p in (serial, qmp):
        p.unlink(missing_ok=True)
    cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "512", "-smp", "2", "-boot", "d", "-cdrom", str(iso),
           "-drive", f"file={disk},format=raw,if=ide", "-display", "none", "-vga", "std", "-nic", "none",
           "-monitor", "none", "-serial", f"file:{serial}", "-qmp", f"unix:{qmp},server=on,wait=off"]
    with subprocess.Popen(cmd, stderr=subprocess.DEVNULL) as vm:
        def log():
            return serial.read_text(errors="replace") if serial.exists() else ""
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

                def key(*names):
                    q("send-key", keys=[{"type": "qcode", "data": n} for n in names], **{"hold-time": 45})
                    time.sleep(0.15)

                def screen():
                    q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                    raw = dump.read_bytes()[::2]
                    return "\n".join(raw[i:i + 80].decode("ascii", "replace").rstrip(" \0") for i in range(0, len(raw), 80))

                def click(x, y):
                    q("input-send-event", events=[{"type": "abs", "data": {"axis": a, "value": round(v * 32767 / (s - 1))}}
                                                  for a, v, s in (("x", x, W), ("y", y, H))])
                    time.sleep(0.15)
                    for down in (True, False):
                        q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
                        time.sleep(0.15)

                q("qmp_capabilities")
                if text_mode:
                    time.sleep(2.5)
                    for k in ("down", "down", "ret"):      # GRUB: the text shell
                        key(k)
                    wait(lambda: "Starting text shell" in log(), "VGA shell", 60)
                    time.sleep(0.7)
                    for word in ("root", "root"):
                        for c in word:
                            key(c)
                        key("ret")
                    wait(lambda: "root@kos:" in screen(), "root prompt")
                else:
                    wait(lambda: "BOOT STAGE: Complete" in log(), "boot", 120)
                    time.sleep(3)
                    for k in ("tab", *"root", "ret"):
                        key(k)
                    wait(lambda: "Threaded shell created" in log(), "desktop", 60)
                    time.sleep(4)
                steps(q, key, screen, click, log)
                q("quit")
        except Exception:
            print(log()[-5000:])
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=10)


def typed_back(layout):
    """Types SYMBOLS at the text shell's prompt with `layout`'s keys and
    checks the screen shows them"""
    def steps(q, key, screen, click, log):
        for c in SYMBOLS:
            q("send-key", keys=kos_keys.events(c, layout), **{"hold-time": 45})
            time.sleep(0.15)
        time.sleep(0.8)
        line = [ln for ln in screen().splitlines() if ln.startswith("root@kos:")][-1]
        typed = line.split("# ", 1)[-1] if "# " in line else line.split("$ ", 1)[-1]
        if typed != SYMBOLS:
            raise RuntimeError(f"{layout}: typed {SYMBOLS!r}, the screen shows {typed!r}")
    return steps


def run(iso, seed, work):
    disk = work / "disk.img"
    shutil.copyfile(seed, disk)
    subprocess.run(["mdel", "-i", str(disk), "::/ETC/KEYBOARD.CFG"], capture_output=True)   # a fresh disk

    boot(iso, disk, work, True, typed_back("es"))
    print("ES by default: every symbol typed on a Spanish keyboard came out right", flush=True)

    def to_us(q, key, screen, click, log):
        click(*KEYBOARD_BUTTON)
        time.sleep(1)
        key("up")                                     # from ES (selected) to US
        key("ret")
        wait(lambda: "keyboard: layout US (saved)" in log(), "the button's menu set US")
    boot(iso, disk, work, False, to_us)
    saved = subprocess.run(["mtype", "-i", str(disk), "::/ETC/KEYBOARD.CFG"], check=True,
                           capture_output=True, text=True).stdout
    if saved.strip() != "layout=us":
        raise RuntimeError(f"/ETC/KEYBOARD.CFG holds {saved!r}")
    print("Taskbar: the keyboard button set US and saved it", flush=True)

    def us_back(q, key, screen, click, log):
        if "keyboard: layout US (from /ETC/KEYBOARD.CFG)" not in log():
            raise RuntimeError("the saved layout was not loaded")
        typed_back("us")(q, key, screen, click, log)
    boot(iso, disk, work, True, us_back)
    print("US after a restart: loaded from the disk, every symbol right", flush=True)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-keyboard-") as tmp:
        run(a.iso.resolve(strict=True), a.seed.resolve(strict=True), Path(tmp))
    print("Keyboard layout: PASS")


if __name__ == "__main__":
    main()
