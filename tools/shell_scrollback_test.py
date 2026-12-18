#!/usr/bin/env python3
"""Real keyboard/framebuffer checks for scrollback in both KOs shell frontends."""
from pathlib import Path
import json
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import picture, pixel, wait

BG = bytes.fromhex("0e131b")
FG = bytes.fromhex("cbd5e1")
SOURCE = Path(__file__).resolve().parents[1]
FONT = (SOURCE / "kernel/src/graphics/font8x8_basic.cpp").read_text()
GLYPHS = [
    tuple(int(b, 16) for b in re.findall(r"0x[0-9A-Fa-f]{2}", line))
    for line in re.findall(r"\{(?:0x[0-9A-Fa-f]{2},?){8}\}", FONT)
]


def glyph_run_origin(frame, char):
    width, height, rgb = frame
    glyph = GLYPHS[ord(char) - 32]
    patterns = [b"".join(FG if bits & (1 << bit) else BG for bit in range(8)) * 18
                for bits in glyph]
    start = max(range(8), key=lambda r: len(set(patterns[r])) if glyph[r] else -1)
    if not glyph[start]:
        return False
    stride = width * 3
    offset = rgb.find(patterns[start])
    while offset >= 0:
        origin = offset - start * 2 * stride
        if origin >= 0 and origin % stride + len(patterns[start]) <= stride and offset % 3 == 0:
            if all(rgb[origin + i * 2 * stride:origin + i * 2 * stride + len(p)] == p
                   for i, p in enumerate(patterns)):
                return (origin % stride) // 3, origin // stride
        offset = rgb.find(patterns[start], offset + 3)
    return None


def run(iso, seed, graphical, temp):
    disk, serial, qmp, dump = (temp / n for n in ("scratch.img", "serial.log", "qmp.sock", "screen"))
    shutil.copyfile(seed, disk)
    output = temp / "scroll.txt"
    output.write_text(("A" * 36 + "\n") * 45 + ("Q" * 36 + "\n") * 240
                      + ("Y" * 36 + "\n") * 22 + ("Z" * 36 + "\n") * 22 + "X" * 36 + "\n")
    subprocess.run(["mcopy", "-i", str(disk), str(output), "::/home/scroll.txt"], check=True)
    if graphical:
        desktop = temp / "scroll.des"
        desktop.write_text("[Desktop Entry]\nName=Scrollback test\nExec=builtin:terminal\nX-KOS-Autostart=true\n")
        subprocess.run(["mcopy", "-i", str(disk), str(desktop), "::/USR/SHARE/DESKTOP/"], check=True)

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with subprocess.Popen([
        "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", "2",
        "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide,snapshot=on",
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

                    def q(method, **args):
                        stream.write(json.dumps({"execute": method, "arguments": args}).encode() + b"\n")
                        stream.flush()
                        while (line := stream.readline()):
                            reply = json.loads(line)
                            if "error" in reply:
                                raise RuntimeError(reply["error"])
                            if "return" in reply:
                                return reply["return"]
                        raise RuntimeError("QMP closed")

                    def key(name):
                        q("send-key", keys=[{"type": "qcode", "data": name}], **{"hold-time": 40})
                        time.sleep(0.13)

                    def type_text(value):
                        for c in value:
                            key({" ": "spc", ".": "dot", "/": "slash"}.get(c, c))

                    def shot():
                        q("screendump", filename=str(dump))
                        return picture(dump)

                    def see(letter):
                        if graphical:
                            return glyph_run_origin(shot(), letter)
                        q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                        return (letter.encode() * 18) in dump.read_bytes()[::2]

                    q("qmp_capabilities")
                    # The stock cat.elf used for the long output fixture is
                    # a legacy program. Never rely on a Ring 0 fallback.
                    time.sleep(2.5)
                    for k in ("down",) * (3 if graphical else 4) + ("ret",):
                        key(k)
                    if not graphical:
                        wait(lambda: "Starting text shell" in log(), "text shell")
                        time.sleep(0.7)
                        for part in ("root", "root"):
                            type_text(part)
                            key("ret")
                    else:
                        wait(lambda: "BOOT STAGE: Complete" in log(), "graphical boot", 55)
                        for k in ("tab", *"root", "ret"):
                            key(k)
                        wait(lambda: log().count("Threaded shell created") >= 2, "visible terminal")
                        # The autostart and default shell are created before
                        # the desktop finishes switching focus after login.
                        time.sleep(1.1)
                        key("ret")
                        time.sleep(0.35)
                    type_text("cat /home/scroll.txt")
                    key("ret")
                    wait(lambda: see("X"), "latest output visible")
                    if see("Q"):
                        raise RuntimeError("Old rows visible before scrolling")
                    key("pgup")
                    wait(lambda: see("Y") and not see("X"), "PageUp shows older output")
                    for _ in range(15):
                        key("pgup")
                    wait(lambda: see("Q") and not see("A"), "oldest retained page after ring wraps")
                    for _ in range(15):
                        key("pgdn")
                    wait(lambda: see("X"), "PageDown returns to latest output")
                    key("pgup")
                    wait(lambda: see("Y") and not see("X"), "history shown again")
                    key("x")
                    wait(lambda: see("X"), "typing returns to live screen")
                    if graphical:
                        frame = shot()
                        w, h, _ = frame
                        origin = glyph_run_origin(frame, "X")
                        if not origin:
                            raise RuntimeError("Could not locate current output for mouse checks")
                        x, y = origin
                        track = bytes.fromhex("1f2a38")
                        thumb = bytes.fromhex("9bafc7")
                        dragging = bytes.fromhex("cbdeef")

                        def find_bar():
                            f = shot()
                            # The marker's first matched glyph can be one cell
                            # into its repeated line. Search the right gutter.
                            best = []
                            center_x = None
                            for column in range(x + 610, min(w, x + 650)):
                                ys = [yy for yy in range(max(0, y - 405), min(h, y + 100))
                                      if pixel(f, column, yy) in (track, thumb, dragging)]
                                if len(ys) > len(best):
                                    center_x, best = column, ys
                            return (center_x + 2, best[0] - 6) if len(best) >= 160 else None

                        def move(mx, my):
                            q("input-send-event", events=[
                                {"type": "abs", "data": {"axis": "x", "value": round(mx * 32767 / (w - 1))}},
                                {"type": "abs", "data": {"axis": "y", "value": round(my * 32767 / (h - 1))}},
                            ])
                            time.sleep(0.16)

                        def press(down):
                            q("input-send-event", events=[
                                {"type": "btn", "data": {"button": "left", "down": down}}])
                            time.sleep(0.16)

                        def bar_pixel():
                            return pixel(shot(), track_x, top + 18)

                        def thumb_y():
                            f = shot()
                            ys = [yy for yy in range(top + 6, min(h, top + 408))
                                  if pixel(f, track_x, yy) == thumb]
                            return ys[len(ys) // 2] if ys else None

                        move(x + 360, y - 125)
                        wait(lambda: not find_bar(), "bar hidden away from the right edge")
                        move(x + 634, y - 135)
                        track_x, top = wait(find_bar, "hover reveals the scrollbar", 8)
                        ty = wait(thumb_y, "scrollbar thumb at the bottom")
                        move(track_x, ty)
                        press(True)
                        move(x + 380, top + 11)
                        wait(lambda: see("Q") and not see("X"), "drag to older output")
                        wait(lambda: pixel(shot(), track_x, top + 18) == dragging,
                             "drag remains captured outside the gutter")
                        press(False)
                        wait(lambda: bar_pixel() == BG, "bar hides when dragging ends outside")
                        move(track_x - 8, top + 90)
                        ty = wait(thumb_y, "scrollbar thumb at the top")
                        move(track_x, ty)
                        press(True)
                        move(x + 390, top + 409)
                        press(False)
                        wait(lambda: see("X"), "drag back to latest output")
                        move(track_x - 8, top + 100)
                        wait(lambda: bar_pixel() == track, "track available for click")
                        move(track_x, top + 9)
                        press(True)
                        press(False)
                        wait(lambda: see("Q") and not see("X"), "click track seeks into history")
                        print("Scrollback bar: PASS (edge hover, hide, drag capture and track click)")
                    q("quit")
                    vm.wait(timeout=8)
        except Exception:
            print(log()[-9000:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)
    print("Scrollback: PASS (" + ("graphical pixels" if graphical else "VGA text bytes") + ")")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: shell_scrollback_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for graphical in (False, True):
        with tempfile.TemporaryDirectory(prefix="kos-scrollback-") as work:
            run(iso, seed, graphical, Path(work))
