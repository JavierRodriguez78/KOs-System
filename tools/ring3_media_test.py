#!/usr/bin/env python3
"""Verify graphics, keyboard, PCM and cleanup from actual isolated ELF32s."""
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import wave
from array import array

sys.dont_write_bytecode = True
from context_menu_test import picture, pixel, wait

TOP, BOTTOM = bytes.fromhex("22c195"), bytes.fromhex("aa34da")

_KEYBOARD_PCM_OK = "ring3-media: keyboard event and PCM ok"
_WINDOW_CLOSED = "UI: window closed"


def keyboard_pcm_ok(log):
    """Require the full success line, including the observed SMP interruption."""
    # The window manager may log a complete close notification in the middle
    # of the user's console write. Allow precisely that one interruption;
    # do not join other lines or accept a partial success marker.
    lines = log.split("\n")
    for i, line in enumerate(lines[:-1]):
        if line == _KEYBOARD_PCM_OK:
            return True
        if line.endswith(_WINDOW_CLOSED) and i + 1 < len(lines) - 1:
            prefix = line[:-len(_WINDOW_CLOSED)]
            suffix = lines[i + 1]
            if prefix and suffix and prefix + suffix == _KEYBOARD_PCM_OK:
                return True
    return False


def frame_location(frame):
    width, height, rgb = frame
    key = TOP * 96
    start = rgb.find(key)
    while start >= 0:
        if start % 3 == 0:
            x, y = start // 3 % width, start // 3 // width
            if (x + 95 < width and y + 71 < height
                    and pixel(frame, x + 24, y + 32) == TOP
                    and pixel(frame, x + 48, y + 71) == BOTTOM):
                return x, y
        start = rgb.find(key, start + 3)
    return None


def verify_wav(path):
    with wave.open(str(path), "rb") as wav:
        if wav.getnchannels() != 2 or wav.getsampwidth() != 2:
            raise RuntimeError("Unexpected captured PCM layout")
        rate = wav.getframerate()
        samples = array("h", wav.readframes(wav.getnframes()))
    if sys.byteorder != "little":
        samples.byteswap()
    mono = samples[::2]
    stride = rate // 20
    matching = 0
    for start in range(0, len(mono) - stride, stride):
        period = mono[start:start + stride]
        edges = sum(a < 0 <= b for a, b in zip(period, period[1:]))
        if max(period) > 4000 and min(period) < -4000 and 20 <= edges <= 24:
            matching += 1
    if matching < 5:
        raise RuntimeError(f"No sustained 440 Hz signal in WAV ({matching} matching 50ms blocks)")
    print(f"PCM: {matching * 50} ms of 440 Hz verified in QEMU WAV capture")


def run(iso, seed, work, cpus):
    disk, sockpath, ppm, serial, wav = [work / name for name in
                                         ("media.img", "qmp.sock", "frame.ppm", "serial.log", "audio.wav")]
    shutil.copyfile(seed, disk)
    for folder in ("::/home/users", "::/home/users/0"):
        if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
            subprocess.run(["mmd", "-i", str(disk), folder], check=True)

    def log():
        return serial.read_text(errors="replace") if serial.exists() else ""

    with subprocess.Popen([
        "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
        "-boot", "d", "-cdrom", str(iso), "-drive", f"file={disk},format=raw,if=ide,snapshot=on",
        "-display", "none", "-nic", "none", "-monitor", "none", "-serial", f"file:{serial}",
        "-qmp", f"unix:{sockpath},server=on,wait=off", "-audiodev", f"wav,id=out,path={wav}",
        "-device", "intel-hda", "-device", "hda-duplex,audiodev=out",
    ]) as vm:
        try:
            wait(sockpath.exists, "QMP socket")
            with socket.socket(socket.AF_UNIX) as sock:
                sock.settimeout(8)
                sock.connect(str(sockpath))
                with sock.makefile("rwb") as stream:
                    json.loads(stream.readline())

                    def q(name, **args):
                        stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
                        stream.flush()
                        while (line := stream.readline()):
                            reply = json.loads(line)
                            if "error" in reply:
                                raise RuntimeError(reply["error"])
                            if "return" in reply:
                                return reply["return"]
                        raise RuntimeError("QMP closed")

                    def screen():
                        q("screendump", filename=str(ppm))
                        return picture(ppm)

                    def key(name):
                        q("send-key", keys=[{"type": "qcode", "data": name}], **{"hold-time": 40})
                        time.sleep(0.13)

                    q("qmp_capabilities")
                    wait(lambda: "BOOT STAGE: Complete" in log(), "kernel boot", 60)
                    for k in ("tab", *"root", "ret"):
                        key(k)
                    def reached(token):
                        content = log()
                        if "ring3-media: FAIL" in content:
                            raise RuntimeError("Kernel probe reports failure")
                        return token in content
                    wait(lambda: reached("ring3-media: ownership ok"), "peer ownership check", 40)
                    wait(lambda: frame_location(screen()), "both user-drawn bands", 10)
                    key("m")
                    wait(lambda: reached("ring3-media: PASS"), "media probe and cleanup", 35)
                    if not keyboard_pcm_ok(log()) or \
                       "ring3-media: user exception 6 reaped" not in log():
                        raise RuntimeError("Missing event or faulted process checks")
                    wait(lambda: not frame_location(screen()), "user windows disappear", 10)
                    q("quit")
                    vm.wait(timeout=10)
        except Exception:
            print(log()[-14000:], file=sys.stderr)
            raise
        finally:
            if vm.poll() is None:
                vm.send_signal(signal.SIGTERM)
                vm.wait(timeout=10)
    verify_wav(wav)
    print(f"Ring 3 media: PASS ({cpus} vCPU)")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_media_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in ([int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1, 4)):
        with tempfile.TemporaryDirectory(prefix="kos-ring3-media-") as directory:
            run(iso, seed, Path(directory), cpus)
