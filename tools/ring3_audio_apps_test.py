#!/usr/bin/env python3
"""Exercise the actual Ring 3 audio commands and verify QEMU HDA output."""
from array import array
import math
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import wave

sys.dont_write_bytecode = True
from audio_test import WINDOW, analyse, tone_amplitudes
from context_menu_test import wait
from make_ogg import encode_cmd
from shell_scrollback_test import glyph_text_origin, run
from types import SimpleNamespace


def tone(path, hz, rate, channels, seconds):
    pcm = array("h", (int(math.sin(2 * math.pi * hz * n / rate) * 9500)
                      for n in range(round(rate * seconds)) for _ in range(channels)))
    if sys.byteorder != "little":
        pcm.byteswap()
    with wave.open(str(path), "wb") as w:
        w.setparams((channels, 2, rate, 0, "NONE", "not compressed"))
        w.writeframes(pcm.tobytes())


class Audio:
    def __init__(self, hda):
        self.hda = hda

    def prepare(self, disk, work):
        wav = work / "tone.wav"
        tone(wav, 660, 44100, 1, 1.2)
        long = work / "long.wav"
        tone(long, 1110, 48000, 2, 12)
        ogg_in = work / "vorbis.wav"
        tone(ogg_in, 880, 48000, 2, 1.2)
        ogg = work / "tone.ogg"
        encode_cmd(SimpleNamespace(wav=str(ogg_in), out=str(ogg), quality=0.4,
                                   title="Ring3 probe", artist=None))
        bad = work / "bad.dat"
        bad.write_bytes(b"not an audio stream\n")
        for path in (wav, long, ogg, bad):
            subprocess.run(["mcopy", "-i", str(disk), str(path), "::/home/examples/"], check=True)

    def qemu_args(self, work):
        if not self.hda:
            return []
        return ["-audiodev", f"wav,id=out,path={work / 'capture.wav'}",
                "-device", "intel-hda", "-device", "hda-duplex,audiodev=out"]

    def exercise(self, shot, q, type_text, key):
        def command(line):
            time.sleep(0.35)
            type_text(line)
            key("ret")
            time.sleep(0.35)

        def shown(msg, timeout=30):
            return wait(lambda: glyph_text_origin(shot(), msg), msg, timeout)

        command("cd /home/examples")
        if not self.hda:
            command("audiodemo")
            # The terminal clips the first pixel column of the first glyph.
            shown("udiodemo: no sound card")
        command("playwav -i tone.wav")
        shown("44100 Hz, mono")
        command("playogg -t tone.ogg")
        shown("decoded 57600 frames")
        command("playwav bad.dat")
        shown("not a WAV file")
        command("playogg bad.dat")
        shown("not an Ogg file")
        command("playwav /etc/network.cfg")
        shown("network.cfg: cannot open it")
        if not self.hda:
            command("playwav tone.wav")
            shown("tone.wav: no sound card")
            command("playogg tone.ogg")
            shown("tone.ogg: no sound card")
            print("No HDA: all three commands return errors cleanly")
            return

        command("audiodemo play 440 1200")
        shown("played 57600 frames at 440 Hz")
        command("playwav tone.wav")
        shown("(52920 frames,")
        command("playwav long.wav")
        shown("laywav: playing; Esc or q stops")
        time.sleep(0.65)
        key("q")
        shown("laywav: stopped at")
        command("playogg tone.ogg")
        shown("(57600 frames,")
        command("/bin/playogg.elf")
        shown("Ring 0 programs are disabled")
        print("HDA: tone, mono WAV, Ogg, cancellation and another playback completed")

    def verify_capture(self, work):
        rate, _, left = analyse(str(work / "capture.wav"))
        for hz, low, high in ((440, 700, 1600), (660, 700, 1600),
                              (880, 700, 1600), (1110, 100, 4500)):
            windows = tone_amplitudes(left, rate, hz)
            ms = sum(a > 2100 for a in windows) * WINDOW * 1000 / rate
            print(f"HDA capture: {hz} Hz for {ms:.0f} ms")
            if not low <= ms <= high:
                raise RuntimeError(f"Expected {low}–{high} ms, heard {ms:.0f} ms at {hz} Hz")


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit("usage: ring3_audio_apps_test.py <iso> <seed> [1|4|off]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    for mode in ([sys.argv[3]] if len(sys.argv) == 4 else ["1", "4", "off"]):
        os.environ["KOS_QEMU_CPUS"] = "1" if mode == "off" else mode
        scenario = Audio(mode != "off")
        with tempfile.TemporaryDirectory(prefix="kos-audio-apps-") as work:
            run(iso, seed, True, Path(work), scenario=scenario)
            if scenario.hda:
                scenario.verify_capture(Path(work))
        print(f"Ring 3 audio apps ({mode}): PASS")


if __name__ == "__main__":
    main()
