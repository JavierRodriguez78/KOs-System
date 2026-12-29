#!/usr/bin/env python3
"""System Info's Hardware tab, in QEMU (#334).

Boots the desktop with test identifiers in SMBIOS types 1 and 2 and the
Hardware Info window started at login, then as root:
  - the Hardware tab shows the computer with its identifiers hidden;
  - every view (Computer, Board, BIOS/UEFI, Memory, Disks, PCI) has data or
    an explanation;
  - Copy summary puts text without identifiers on the clipboard, and Ctrl+V
    pastes it into the terminal's command line as one line;
  - Reveal IDs shows the serial number; Copy IDs copies it; Hide IDs and a
    change of view hide it again.
No identifier may reach the serial log.

usage: hwinfo_tab_test.py ISO SEED_IMAGE [SHOTS_DIR]
"""
import json
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import picture, wait
from shell_scrollback_test import glyph_text_origin
from kos_keys import events

W, H = 1280, 800
SERIAL = "KOSTAB3340"
BOARD_SERIAL = "KOSTBB3341"
UUID = "1C3A9C3E-5D11-4E2A-8F60-3340C0FFEE02"
SECRETS = (SERIAL, BOARD_SERIAL, UUID, UUID.lower())
VALUE = bytes.fromhex("e2e8f0")      # theme::kTextPrimary
LABEL = bytes.fromhex("94a3b8")      # theme::kTextSecondary
WHITE = bytes.fromhex("ffffff")
ACCENT = bytes.fromhex("3b82f6")     # theme::kAccent (headings)
TERM = bytes.fromhex("cbd5e1")       # terminal text
# Taskbar buttons after login: process monitor, hardware info, file browser, shell
HARDWARE_BUTTON = (233, 789)
SHELL_BUTTON = (449, 789)

AUTOSTART = """[Desktop Entry]
Name=Hardware Info
Comment=CPU, memory, disks and devices
Exec=builtin:hardware
Icon=hardware.png
Type=Application
Terminal=false
Categories=System;
X-KOS-Position=Center
X-KOS-Autostart=true
X-KOS-Category=System
X-KOS-Priority=30
"""


def run(iso: Path, seed: Path, work: Path, shots: Path | None) -> None:
    image = work / "disk.img"
    shutil.copyfile(seed, image)
    (work / "hardware.desktop").write_text(AUTOSTART)
    subprocess.run(["mcopy", "-o", "-i", str(image), str(work / "hardware.desktop"),
                    "::/usr/share/desktop/HARDWARE.DES"], check=True)
    serial, qmp, dump = work / "serial.log", work / "qmp.sock", work / "screen.ppm"
    cmd = ["qemu-system-i386", "-accel", "tcg", "-m", "512", "-smp", "2", "-boot", "d", "-cdrom", str(iso),
           "-drive", f"file={image},format=raw,if=ide", "-display", "none", "-vga", "std", "-nic", "none",
           "-audiodev", "none,id=snd", "-monitor", "none", "-serial", f"file:{serial}",
           "-qmp", f"unix:{qmp},server=on,wait=off",
           "-smbios", f"type=1,manufacturer=KOs Test Labs,product=TAB-334,serial={SERIAL},uuid={UUID}",
           "-smbios", f"type=2,manufacturer=KOs Test Labs,product=TBB-334,serial={BOARD_SERIAL}"]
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

                def frame():
                    q("screendump", filename=str(dump))
                    return picture(dump)

                box = [None]   # the Hardware Info window: (x0, y0, x1, y1)

                def find(text, fg=VALUE, step=1, anywhere=False):
                    width, height, rgb = frame()
                    if anywhere or not box[0]:
                        return glyph_text_origin((width, height, rgb), text, fg, step)
                    x0, y0, x1, y1 = box[0]
                    x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, width), min(y1, height)
                    crop = b"".join(rgb[(y * width + x0) * 3:(y * width + x1) * 3] for y in range(y0, y1))
                    at = glyph_text_origin((x1 - x0, y1 - y0, crop), text, fg, step)
                    return (at[0] + x0, at[1] + y0) if at else None

                def seen(text, fg=VALUE, what=None, seconds=20, step=1, anywhere=False):
                    try:
                        return wait(lambda: find(text, fg, step, anywhere), what or text, seconds)
                    except RuntimeError:
                        shot("missing")
                        raise

                def click(x, y):
                    q("input-send-event", events=[{"type": "abs", "data": {"axis": a, "value": round(v * 32767 / (s - 1))}}
                                                  for a, v, s in (("x", x, W), ("y", y, H))])
                    time.sleep(0.2)
                    for down in (True, False):
                        q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
                        time.sleep(0.2)
                    # The pointer would hide the text drawn under it next
                    q("input-send-event", events=[{"type": "abs", "data": {"axis": a, "value": round(v * 32767 / (s - 1))}}
                                                  for a, v, s in (("x", 1200, W), ("y", 700, H))])
                    time.sleep(0.6)

                def press(text, fg):
                    x, y = seen(text, fg, f"button {text}")
                    click(x + 4 * len(text), y + 3)

                def key(*k):
                    q("send-key", keys=[{"type": "qcode", "data": c} for c in k], **{"hold-time": 60})
                    time.sleep(0.25)

                def log():
                    return serial.read_text(errors="replace") if serial.exists() else ""

                q("qmp_capabilities")
                wait(lambda: "BOOT STAGE: Complete" in log(), "boot", 150)
                time.sleep(3)
                before = log().count("Threaded shell created")
                for k in ("tab", *"root", "ret"):
                    key(k)
                wait(lambda: log().count("Threaded shell created") > before, "desktop after login", 60)
                time.sleep(4)
                shot("desktop")

                # The window, found by its Hardware tab
                tab = seen("Hardware", LABEL, "Hardware tab", anywhere=True)
                box[0] = (tab[0] - 120, tab[1] - 40, tab[0] + 720, tab[1] + 240)

                # The Hardware tab, Computer view: identifiers hidden
                press("Hardware", LABEL)
                seen("KOs Test Labs", what="computer manufacturer")
                seen("TAB-334", what="computer product")
                seen("hidden (reveal to show)", what="serial hidden")
                seen("press Reveal IDs", LABEL, "access state")
                assert not find(SERIAL) and not find(UUID), "identifier visible before Reveal IDs"
                shot("computer")

                # Every view has data or an explanation
                for view, text, fg in (("Board", "TBB-334", VALUE), ("BIOS/UEFI", "SeaBIOS", VALUE),
                                       ("Memory", "DIMM 0", LABEL), ("Disks", "ata0-master", LABEL),
                                       ("PCI", "00:00.0", LABEL)):
                    press(view, VALUE)
                    seen(text, fg, f"{view} view")
                    seen("Source", LABEL, f"{view} source")
                    shot(view.replace("/", "-").lower())

                # Copy summary, then paste in the terminal: no identifier
                press("Computer", VALUE)
                seen("KOs Test Labs")
                press("Copy summary", VALUE)
                seen("Summary copied", LABEL, "copy status")
                click(*SHELL_BUTTON)      # raises and focuses the terminal
                time.sleep(1.5)
                key("ctrl", "v")
                seen("KOs hardware summary (no serial numbers or UUIDs)", TERM, "pasted summary", step=2, anywhere=True)
                shot("pasted-summary")
                assert not glyph_text_origin(frame(), SERIAL, TERM, 2), "serial pasted with the summary"

                # Reveal, copy and hide identifiers
                click(*HARDWARE_BUTTON)   # the taskbar brings the window back to the front
                seen("Copy summary", VALUE, "hardware window again")
                press("Reveal IDs", VALUE)
                seen(SERIAL, what="revealed serial")
                seen(UUID, what="revealed UUID")
                seen("shown (revealed by an administrator)", LABEL, "revealed state")
                shot("revealed")
                press("Copy IDs", VALUE)
                seen("Identifiers copied", LABEL, "copied identifiers status")
                click(*SHELL_BUTTON)
                time.sleep(1.5)
                key("ret")                # runs (and fails on) the pasted summary line: a fresh prompt
                time.sleep(1.5)
                key("ctrl", "v")
                seen(f"System serial number: {SERIAL}", TERM, "pasted identifiers", step=2, anywhere=True)
                shot("pasted-identifiers")
                key("ret")
                click(*HARDWARE_BUTTON)
                seen("Hide IDs", WHITE, "hardware window with identifiers revealed")
                press("Hide IDs", WHITE)
                seen("hidden (reveal to show)", what="hidden again")
                assert not find(SERIAL), "serial still visible after Hide IDs"
                press("Reveal IDs", VALUE)
                seen(SERIAL, what="revealed again")
                press("Board", VALUE)
                seen("TBB-334")
                assert not find(BOARD_SERIAL), "a change of view kept the identifiers revealed"

                # lshw (#335) in the desktop terminal: the same views, the serial for root on request
                def type_line(line):
                    for ch in line:
                        q("send-key", keys=events(ch), **{"hold-time": 40})
                        time.sleep(0.08)
                    key("ret")
                    time.sleep(1)

                click(*SHELL_BUTTON)
                time.sleep(1.5)
                type_line("clear")
                type_line("lshw")
                seen("Board: KOs Test Labs TBB-334", TERM, "lshw overview in the terminal", step=2, anywhere=True)
                assert not find(SERIAL, TERM, 2, True), "plain lshw showed a serial number"
                shot("lshw")
                type_line("clear")
                type_line("lshw -s computer --serials")
                seen(f"Serial number: {SERIAL}", TERM, "lshw --serials as root", step=2, anywhere=True)
                shot("lshw-serials")
                shot("hidden-after-view-change")

                leaked = [s for s in SECRETS if s in log()]
                assert not leaked, f"{len(leaked)} identifier(s) in the serial log"
                print("Hardware tab: views, hidden identifiers, summary copy and paste, reveal/copy/hide, lshw in the terminal: PASS",
                      flush=True)
        finally:
            vm.kill()
            vm.wait()


def main() -> int:
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        return 2
    iso, seed = (Path(p).resolve(strict=True) for p in sys.argv[1:3])
    shots = Path(sys.argv[3]).resolve() if len(sys.argv) == 4 else None
    if shots:
        shots.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="kos-hwtab-") as raw:
        run(iso, seed, Path(raw), shots)
    print("hardware tab in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
