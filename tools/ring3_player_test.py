#!/usr/bin/env python3
"""Exercise the Applications-menu player with real WAV/Ogg and optional HDA."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace

sys.dont_write_bytecode = True
from audio_test import WINDOW, analyse, tone_amplitudes
from context_menu_test import wait
from ide_project_wizard_test import band
from make_ogg import encode_cmd
from ring3_audio_apps_test import tone
from shell_scrollback_test import glyph_text_origin, run

PANEL = bytes.fromhex("1c2230")
TEXT = bytes.fromhex("dce2ee")
DIM = bytes.fromhex("828ca0")
ERROR = bytes.fromhex("ff6e64")
MENU = bytes.fromhex("e2e8f0")


class Player:
    def __init__(self, mode):
        self.mode = mode

    def prepare(self, disk, work):
        wav = work / "wavproof.wav"
        tone(wav, 710, 44100, 1, 10)
        source = work / "vorbis.wav"
        tone(source, 930, 48000, 2, 10)
        ogg = work / "oggproof.ogg"
        encode_cmd(SimpleNamespace(wav=str(source), out=str(ogg), quality=0.4,
                                   title="Ring3 Ogg", artist=None))
        bad = work / "badproof.wav"
        bad.write_bytes(b"not valid audio")
        for p in (wav, ogg, bad):
            subprocess.run(["mcopy", "-i", str(disk), str(p), "::/home/examples/"], check=True)
        for directory in ("::/home/users", "::/home/users/21"):
            if subprocess.run(["mdir", "-i", str(disk), directory], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), directory], check=True)
        subprocess.run(["mcopy", "-i", str(disk), str(ogg), "::/home/users/21/private.ogg"], check=True)
        if self.mode == "off":
            # Compatibility: simulate a disk that still has the old launcher.
            entry = "::/usr/share/desktop/PLAYER.DES"
            old = subprocess.check_output(["mtype", "-i", str(disk), entry])
            local = work / "player.desktop"
            assert b"Exec=builtin:player" in old
            local.write_bytes(old.replace(b"Exec=builtin:player", b"Exec=/bin/player.elf"))
            subprocess.run(["mcopy", "-o", "-i", str(disk), str(local), entry], check=True)

    def qemu_args(self, work):
        if self.mode == "off":
            return []
        return ["-audiodev", f"wav,id=out,path={work / 'capture.wav'}",
                "-device", "intel-hda", "-device", "hda-duplex,audiodev=out"]

    def exercise(self, shot, q, type_text, key):
        def shown(value, fg, timeout=30, yscale=1):
            return wait(lambda: glyph_text_origin(shot(), value, fg, yscale), value, timeout)

        def click(x, y):
            w, h, _ = shot()
            q("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
                {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}},
            ])
            time.sleep(0.14)
            for down in (True, False):
                q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
                time.sleep(0.14)

        def command(line):
            time.sleep(0.4)
            type_text(line)
            key("ret")
            time.sleep(0.4)

        _, h, _ = shot()
        click(38, h - 10)  # real A button, not the terminal
        mx, my = shown("Music Player", MENU)
        click(mx + 18, my + 3)
        x, y = wait(lambda: band(shot(), PANEL, 318), "Music Player window")
        print("Music Player launched from the Applications menu")
        assert not glyph_text_origin(shot(), "private.ogg", TEXT, 1)

        def select(name):
            sx, sy = shown(name, TEXT)
            click(sx + 5, sy + 3)

        if self.mode == "off":
            select("wavproof.wav")
            shown("No sound card", ERROR)
        else:
            key("pgdn")
            select("badproof.wav")
            shown("not a RIFF/WAVE file", ERROR)
            select("wavproof.wav")
            shown("WAV 16-bit, 44100 Hz mono", DIM)
            time.sleep(0.7)
            click(x + 125, y + 105)       # Stop button
            shown("WAV and Ogg Vorbis", DIM)
            select("oggproof.ogg")
            shown("Ogg Vorbis, 48000 Hz stereo", DIM)
            time.sleep(0.7)
        key("esc")
        wait(lambda: not band(shot(), PANEL, 318), "window closed")

        # The fixed GUI launcher does not grant administrator file reads.
        command("player /home/users/21/private.ogg")
        shown("Path not allowed", ERROR)
        key("esc")
        wait(lambda: not band(shot(), PANEL, 318), "denied-file window closed")

        if self.mode != "off":
            # Reopen after both stop and close; the detached desktop job
            # must have released ownership so the menu can create it again.
            click(38, h - 10)
            mx, my = shown("Music Player", MENU)
            click(mx + 18, my + 3)
            shown("WAV and Ogg Vorbis", DIM)
            key("esc")
            wait(lambda: not band(shot(), PANEL, 318), "reopened window closed")

    def verify_capture(self, work):
        rate, _, left = analyse(str(work / "capture.wav"))
        for hz in (710, 930):
            ms = sum(a > 2300 for a in tone_amplitudes(left, rate, hz)) * WINDOW * 1000 / rate
            print(f"Captured {hz} Hz for {ms:.0f} ms")
            if not 200 <= ms <= 4000:
                raise RuntimeError(f"Expected playback then early cutoff at {hz} Hz")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        raise SystemExit("usage: ring3_player_test.py <iso> <seed> [1|4|off]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    for mode in ([sys.argv[3]] if len(sys.argv) == 4 else ["1", "4", "off"]):
        os.environ["KOS_QEMU_CPUS"] = "1" if mode == "off" else mode
        probe = Player(mode)
        with tempfile.TemporaryDirectory(prefix="kos-player-ring3-") as directory:
            work = Path(directory)
            run(iso, seed, True, work, scenario=probe)
            if mode != "off":
                probe.verify_capture(work)
        print(f"Protected Music Player ({mode}): PASS")
