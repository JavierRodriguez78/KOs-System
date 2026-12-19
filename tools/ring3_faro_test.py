#!/usr/bin/env python3
"""Build and play the real Faro project in the protected graphical IDE."""
from pathlib import Path
import struct
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from ide_project_wizard_test import band, host, run, wait

GROUP = "/home/users/0"
PROJECT = GROUP + "/farotest"
STOCK = "::/home/examples"
SKY = bytes.fromhex("ff0e9b")
HERO = bytes.fromhex("0df291")
PANEL = bytes.fromhex("77a5a4")


class FaroCheck:
    def prepare(self, image, work):
        for path in ("/home/users", GROUP, PROJECT):
            host("mmd", "-i", image, "::" + path)
        host("mcopy", "-s", "-i", image, STOCK + "/faro-src", "::" + PROJECT + "/")
        host("mcopy", "-i", image, STOCK + "/faro.c", "::" + PROJECT + "/")
        manifest = host("mtype", "-i", image, STOCK + "/faro.kcc").decode()
        self.stock_manifest = manifest
        temp = work / "faro.kcc"
        temp.write_text(manifest.replace("name=Faro de Bruma", "name=farotest"))
        host("mcopy", "-i", image, temp, "::" + PROJECT + "/")
        # Leave the stock atlas available. The visible sentinels prove F9
        # uses the selected project's atlas, not an absolute shared fallback.
        atlas = bytearray(host("mtype", "-i", image, STOCK + "/faro-art.bmp"))
        for index, rgb in ((254, SKY), (255, HERO)):
            offset = 54 + index * 4
            atlas[offset:offset + 3] = rgb[::-1]
        for y in range(24, 28):
            offset = 1078 + y * 256
            atlas[offset:offset + 12] = bytes([254]) * 12
        for frame in range(3):
            for y in range(25, 29):
                offset = 1078 + y * 256 + 166 + frame * 16
                atlas[offset:offset + 4] = bytes([255]) * 4
        temp = work / "faro-art.bmp"
        temp.write_bytes(atlas)
        host("mcopy", "-i", image, temp, "::" + PROJECT + "/")

    def exercise(self, log, screen, q, key, write, _click):
        key("f3")
        write(PROJECT + "/faro.kcc")
        key("ret")
        wait(lambda: "kcc-test: opened farotest" in log(), "open Faro project", 30)
        key("f5")
        wait(lambda: "kcc-test: build ok" in log(), "F5 builds Faro", 100)
        key("f9")
        wait(lambda: log().count("kcc-test: build ") > 1, "F9 builds Faro", 100)
        assert "kcc-test: build failed" not in log(), "F9 recompilation failed"
        _, sky_y = wait(lambda: band(screen(), SKY, 24), "F9 opens with the project atlas", 100)
        y = sky_y - 48
        assert band(screen(), PANEL, 248, y + 64, y + 66), "Faro intro visible"
        wait(lambda: band(screen(), PANEL, 146, y + 86, y + 88), "Faro main menu")
        key("down")
        key("ret")
        wait(lambda: band(screen(), PANEL, 236, y + 38, y + 40), "Faro controls menu")
        key("esc")
        wait(lambda: band(screen(), PANEL, 146, y + 86, y + 88), "return from controls")
        key("up")
        key("ret")
        start = wait(lambda: band(screen(), HERO, 4), "player sprite from the project atlas")

        q("send-key", keys=[{"type": "qcode", "data": "right"}], **{"hold-time": 750})
        wait(lambda: (pos := band(screen(), HERO, 4)) and pos[0] > start[0] + 8,
             "keyboard moves the player")
        time.sleep(0.9)
        key("r")
        wait(lambda: band(screen(), HERO, 4) == start, "R restores starting position")
        key("esc")
        wait(lambda: band(screen(), PANEL, 146, y + 86, y + 88), "Escape returns to menu")
        assert not band(screen(), HERO, 4), "game frame still visible after Escape"

        # Close through the game menu; the F9 launcher must see exit 0.
        key("up")
        key("ret")
        wait(lambda: "kcc-test: run exit 0" in log(), "Faro close")
        wait(lambda: not band(screen(), SKY, 24), "closed window is gone")

    def verify(self, image):
        raw = host("mtype", "-i", image, "::" + PROJECT + "/faro.uelf")
        assert raw[:4] == b"\x7fELF" and struct.unpack_from("<I", raw, 36)[0] == 0x4B4F5301
        assert self.stock_manifest == host("mtype", "-i", image, STOCK + "/faro.kcc").decode()
        host("fsck.fat", "-n", image)


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4):
        raise SystemExit("usage: ring3_faro_test.py <iso> <seed> [cpus]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    for cpus in ([int(sys.argv[3])] if len(sys.argv) == 4 else [1, 4]):
        with tempfile.TemporaryDirectory(prefix="kos-faro-ring3-") as directory:
            # A full Faro rebuild writes many sectors. On the disposable
            # copy avoid synchronous host I/O for each emulated sector write.
            run(iso, seed, Path(directory), cpus, isolated=True, project_check=FaroCheck(), disk_cache="writeback")
        print(f"Faro Ring 3, {cpus} vCPU: PASS (F5, F9, atlas, menu, keyboard, reset and close)")
