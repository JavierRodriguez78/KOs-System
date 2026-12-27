#!/usr/bin/env python3
"""Verify guest-only power operations with real terminal and desktop input."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import create_account, switch_account
from context_menu_test import picture, pixel, wait
import kos_keys


def run(iso, seed, cpus, graphical, work):
    disk, serial, qmp, dump = (work / n for n in ("scratch.img", "serial.log", "qmp.sock", "screen"))
    shutil.copyfile(seed, disk)
    events = []

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with subprocess.Popen([
        "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
        "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide,snapshot=on",
        "-display", "none", "-nic", "none", "-monitor", "none", "-no-shutdown",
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
                            if "event" in reply:
                                events.append(reply)
                            if "error" in reply:
                                raise RuntimeError(reply["error"])
                            if "return" in reply:
                                return reply["return"]
                        raise RuntimeError("QMP closed")

                    def key(name):
                        q("send-key", keys=[{"type": "qcode", "data": name}], **{"hold-time": 45})
                        time.sleep(0.13)

                    def command(line):
                        for c in line:
                            q("send-key", keys=kos_keys.events(c), **{"hold-time": 45})
                            time.sleep(0.13)
                        key("ret")

                    def screen():
                        q("pmemsave", val=0xB8000, size=4000, filename=str(dump))
                        raw = dump.read_bytes()[::2]
                        return "\n".join(raw[i:i + 80].decode("ascii", "replace").rstrip(" \0")
                                         for i in range(0, len(raw), 80))

                    def output(line, message):
                        command(line)
                        def appeared():
                            before, marker, after = screen().rpartition(line + "\n")
                            return bool(marker) and message in after
                        wait(appeared, f"{line}: {message}", 20)

                    def shot():
                        q("screendump", filename=str(dump))
                        return picture(dump)

                    def click(x, y, w, h):
                        q("input-send-event", events=[
                            {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
                            {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}},
                        ])
                        time.sleep(0.18)
                        for down in (True, False):
                            q("input-send-event", events=[
                                {"type": "btn", "data": {"button": "left", "down": down}}])
                            time.sleep(0.18)

                    q("qmp_capabilities")
                    if not graphical:
                        time.sleep(2.5)
                        for k in ("down", "down", "ret"):
                            key(k)
                        wait(lambda: "Starting text shell" in log(), "VGA shell", 45)
                        time.sleep(0.7)
                        command("root")
                        command("root")
                        wait(lambda: "root@kos:" in screen(), "root prompt")
                        create_account(command, screen, 'poweruser', 'testpass')
                        switch_account(command,screen,"poweruser","testpass")
                        for name in ("reboot", "shutdown"):
                            output(name + " --confirm", "interactive root session required")
                        assert "power: confirmed" not in log()
                        switch_account(command,screen,"root","root")
                        output("reboot", "Usage: reboot --confirm")
                        output("shutdown --cancel", "power: cancelled")
                        output("shutdown --wrong", "Usage: shutdown --confirm")
                        output("reboot.elf", "Ring 0 programs are disabled")
                        assert "power: confirmed" not in log()
                        # Remove the initial BIOS/boot reset events before the test action.
                        q("query-status")
                        events.clear()
                        command("reboot --confirm")

                        def guest_reset():
                            q("query-status")
                            return "power: confirmed restart" in log() and any(
                                e["event"] == "RESET" and e.get("data", {}).get("guest") is True
                                for e in events)

                        wait(guest_reset, "actual guest reset", 20)
                    else:
                        wait(lambda: "BOOT STAGE: Complete" in log(), "desktop boot", 55)
                        for k in ("tab", *"root", "ret"):
                            key(k)
                        wait(lambda: "Threaded shell initialized" in log(), "desktop login")
                        time.sleep(0.9)
                        w, h, _ = shot()
                        # The applications menu ("A") and its Shut down button
                        # (AppMenuComponent): its confirmation opens above it
                        apps = len(subprocess.run(["mdir", "-b", "-i", str(disk), "::/USR/SHARE/DESKTOP/"],
                                                  check=True, capture_output=True, text=True).stdout.split())
                        menu_h = 18 + 2 + 30 + 4 + apps * 32 + 32
                        button_top = h - 22 - 4 - menu_h + 19 + (menu_h - 20) - 32 + 5
                        button_w = (338 - 8 - 12) // 3
                        menu_x, menu_y = 9 + 2 * (button_w + 6), button_top - 3 * 22 - 2
                        shut_down = menu_x + button_w // 2, button_top + 11

                        def open_confirmation():
                            click(38, h - 11, w, h)
                            time.sleep(1.5)
                            click(*shut_down, w, h)

                        border = bytes.fromhex("2c3647")

                        def shown():
                            frame = shot()
                            return all(pixel(frame, menu_x + x, menu_y) == border
                                       for x in (4, 56, 144, 192))

                        assert not shown(), "Menu border must be absent before opening"
                        open_confirmation()
                        wait(shown, "power confirmation menu")
                        click(menu_x + 78, menu_y + 11, w, h)
                        wait(lambda: not shown(), "cancel closes menu")
                        assert "power: confirmed" not in log()
                        open_confirmation()
                        wait(shown, "power confirmation menu reopened")
                        click(menu_x + 78, menu_y + 55, w, h)
                        wait(lambda: q("query-status")["status"] == "shutdown",
                             "actual guest power-off", 20)
                        assert "power: confirmed shutdown" in log()
                    q("quit")
                    vm.wait(timeout=8)
        except Exception:
            print(log()[-9000:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.terminate()
                vm.wait(timeout=8)
    mode = "desktop cancellation and shutdown" if graphical else "terminal authorization, cancellation and reset"
    print(f"Ring 3 power: PASS ({cpus} vCPU, {mode})")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_power_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in ([int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)):
        for graphical in (False, True):
            with tempfile.TemporaryDirectory(prefix="kos-power-") as directory:
                run(iso, seed, cpus, graphical, Path(directory))
