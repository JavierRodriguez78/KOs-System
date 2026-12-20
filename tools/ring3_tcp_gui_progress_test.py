#!/usr/bin/env python3
"""Prove a second graphical terminal responds during a live TCP wait."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

from context_menu_test import wait
from ring3_tcp_test import recv_exact
from shell_scrollback_test import glyph_text_origin, run

ACCENT = bytes.fromhex("5eead4")


class Scenario:
    def __init__(self, listener, cpus):
        self.listener = listener
        self.cpus = cpus

    def prepare(self, disk, temp):
        config = temp / "network.cfg"
        mode = ("mode=dhcp\n" if self.cpus == 4 else
                "mode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
                "gateway=10.0.2.2\ndns=10.0.2.2\n")
        config.write_text("ifname=eth0\n" + mode, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config),
                        "::/etc/network.cfg"], check=True)

    def qemu_args(self, _temp):
        port = self.listener.getsockname()[1]
        return ["-netdev", f"user,id=tcp,restrict=on,guestfwd=tcp:10.0.2.100:19000-tcp:127.0.0.1:{port}",
                "-device", "e1000,netdev=tcp,mac=52:54:00:12:34:56"]

    def exercise(self, shot, qmp, type_text, key):
        def tab_origin():
            w, _, rgb = shot()
            offset = rgb.find(ACCENT * 115)
            return (offset // 3 % w, offset // 3 // w) if offset >= 0 else None

        def click(x, y):
            w, h, _ = shot()
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": round(x * 32767 / (w - 1))}},
                {"type": "abs", "data": {"axis": "y", "value": round(y * 32767 / (h - 1))}}])
            time.sleep(0.15)
            for down in (True, False):
                qmp("input-send-event", events=[
                    {"type": "btn", "data": {"button": "left", "down": down}}])
                time.sleep(0.18)
            qmp("input-send-event", events=[
                {"type": "abs", "data": {"axis": "x", "value": 0}},
                {"type": "abs", "data": {"axis": "y", "value": 0}}])

        def command(text):
            type_text(text)
            key("ret")

        def shown(text):
            return glyph_text_origin(shot(), text)

        x, y = wait(tab_origin, "first terminal tab")
        with self.listener.accept()[0] as peer:
            peer.settimeout(8)
            command("runuser probe-tcp-gui")
            if recv_exact(peer, 1) != b"W":
                raise RuntimeError("The first tab did not reach a live empty TCP read")
            start = time.monotonic()
            click(x + 126, y - 10)
            wait(lambda: tab_origin() == (x + 116, y), "second tab selected", 3)
            if shown("memory (KiB):"):
                raise RuntimeError("Unexpected output before issuing the second-tab command")
            command("free")
            wait(lambda: shown("memory (KiB):"), "new Ring 3 output drawn in second tab", 4)
            # The host has sent no reply yet: the visible result must precede
            # any opportunity for the first process to conclude successfully.
            peer.sendall(b"R")
            elapsed_ms = round((time.monotonic() - start) * 1000)
            click(x + 15, y - 10)
            wait(lambda: tab_origin() == (x, y), "first tab selected again", 3)
            wait(lambda: shown("GUI wait PASS") and shown("exit 0"),
                 "first tab resumed, cancelled the socket and exited", 8)
            print(f"TCP GUI progress: PASS ({self.cpus} vCPU, "
                  f"second-tab output visible before response in {elapsed_ms} ms)", flush=True)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with socket.socket() as listener, tempfile.TemporaryDirectory(prefix="kos-tcp-gui-") as directory:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            listener.settimeout(10)
            run(iso, seed, True, Path(directory), scenario=Scenario(listener, cpus))
