#!/usr/bin/env python3
"""Up and Down at the shell's prompt walk the lines run before
(kernel/docs/shell_history.md).

1. Text mode, read from the VGA text screen: Up goes back line by line and
   stops at the oldest, Down comes forward and gives back the line being
   typed; empty lines and a line run twice in a row are kept once; only the
   last 50 are kept; a recalled line runs with Enter.
2. A desktop terminal: `cpuadapt` (which answers on the serial line), then
   Up and Enter runs it again.

usage: shell_history_test.py ISO SEED
"""
import argparse
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
import kos_keys  # noqa: E402

STATUS = r"cpuadapt: result=\w+"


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
           "-drive", f"file={disk},format=raw,if=ide,snapshot=on", "-display", "none", "-vga", "std",
           "-nic", "none", "-monitor", "none", "-serial", f"file:{serial}",
           "-qmp", f"unix:{qmp},server=on,wait=off"]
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

                def key(k):
                    q("send-key", keys=kos_keys.events(k), **{"hold-time": 40})
                    time.sleep(0.12)

                def typ(text, enter=True):
                    for c in text:
                        key(c)
                    if enter:
                        key("ret")

                def screen():
                    q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                    raw = dump.read_bytes()[::2]
                    return [raw[i:i + 80].decode("ascii", "replace").rstrip(" \0") for i in range(0, len(raw), 80)]

                q("qmp_capabilities")
                if text_mode:
                    time.sleep(2.5)
                    for k in ("down", "down", "ret"):      # GRUB: the text shell
                        q("send-key", keys=[{"type": "qcode", "data": k}], **{"hold-time": 40})
                        time.sleep(0.15)
                    wait(lambda: "Starting text shell" in log(), "VGA shell", 60)
                    time.sleep(0.7)
                    typ("root")
                    typ("root")
                    wait(lambda: any(ln.startswith("root@kos:") for ln in screen()), "root prompt")
                else:
                    wait(lambda: "BOOT STAGE: Complete" in log(), "boot", 120)
                    time.sleep(3)
                    for k in ("tab", "r", "o", "o", "t", "ret"):
                        q("send-key", keys=[{"type": "qcode", "data": k}], **{"hold-time": 40})
                        time.sleep(0.15)
                    wait(lambda: "Threaded shell created" in log(), "desktop", 60)
                    time.sleep(4)
                    shells = log().count("Threaded shell created")
                    # A terminal of its own, with the keyboard: the "+" button
                    w, h = 1280, 800
                    q("input-send-event", events=[{"type": "abs", "data": {"axis": a, "value": round(v * 32767 / (n - 1))}}
                                                  for a, v, n in (("x", 14, w), ("y", h - 11, h))])
                    time.sleep(0.15)
                    for down in (True, False):
                        q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
                        time.sleep(0.15)
                    wait(lambda: log().count("Threaded shell created") > shells, "a new terminal")
                    time.sleep(3)
                steps(key, typ, screen, log)
                q("quit")
        except Exception:
            print(log()[-4000:])
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=10)


def text_steps(key, typ, screen, log):
    def prompt_line():
        time.sleep(0.4)
        line = [ln for ln in screen() if ln.startswith("root@kos:")][-1]
        return line.split("# ", 1)[1] if "# " in line else ""

    def expect(what, shown):
        got = prompt_line()
        if got != shown:
            raise RuntimeError(f"{what}: the prompt shows {got!r}, expected {shown!r}")

    for line in ("echo uno", "echo dos", "echo dos", "", "echo tres"):
        typ(line)
        time.sleep(0.5)
    typ("ab", enter=False)
    key("up"); expect("Up 1", "echo tres")
    key("up"); expect("Up 2 (the repeat is kept once)", "echo dos")
    key("up"); expect("Up 3", "echo uno")
    key("up"); expect("Up at the oldest", "echo uno")
    key("down"); expect("Down 1", "echo dos")
    key("down"); expect("Down 2", "echo tres")
    key("down"); expect("Down past the newest gives back the typed line", "ab")
    key("down"); expect("Down again", "ab")
    key("backspace"); key("backspace")
    key("up")
    key("ret")
    time.sleep(1)
    if sum(1 for ln in screen() if ln == "tres") < 2:
        raise RuntimeError("Up and Enter did not run `echo tres` again")
    print("text mode: Up/Down walk the lines, repeats and empty lines kept once, Enter runs one", flush=True)

    for i in range(1, 56):                    # 55 more lines: only the last 50 stay
        typ(f"x{i}")
        time.sleep(0.25)
    for _ in range(49):
        key("up")
    expect("Up 49 times", "x7")
    key("up"); expect("Up 50 times: the oldest kept", "x6")
    key("up"); expect("Up 51 times", "x6")
    print("text mode: the last 50 lines are kept", flush=True)


def desktop_steps(key, typ, screen, log):
    typ("cpuadapt")
    wait(lambda: len(re.findall(STATUS, log())) >= 1, "cpuadapt answered")
    time.sleep(1)
    key("up")
    key("ret")
    wait(lambda: len(re.findall(STATUS, log())) >= 2, "Up and Enter ran cpuadapt again")
    print("desktop terminal: Up and Enter ran the last line again", flush=True)


def run(iso, seed, work):
    disk = work / "disk.img"
    shutil.copyfile(seed, disk)
    boot(iso, disk, work, True, text_steps)
    boot(iso, disk, work, False, desktop_steps)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("iso", type=Path)
    p.add_argument("seed", type=Path)
    a = p.parse_args()
    with tempfile.TemporaryDirectory(prefix="kos-history-") as tmp:
        run(a.iso.resolve(strict=True), a.seed.resolve(strict=True), Path(tmp))
    print("Shell history: PASS")


if __name__ == "__main__":
    main()
