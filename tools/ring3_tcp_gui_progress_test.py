#!/usr/bin/env python3
"""Prove a second graphical terminal responds during a live TCP wait."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

from ring3_tcp_test import recv_exact
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import run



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
        tabs = ProgressTabs(shot, qmp, type_text, key)
        tabs.prepare_second()
        with self.listener.accept()[0] as peer:
            peer.settimeout(8)
            tabs.command("runuser probe-tcp-gui")
            if recv_exact(peer, 1) != b"W":
                raise RuntimeError("The first tab did not reach a live empty TCP read")
            start = time.monotonic()
            tabs.fresh_second_result()
            # Release the pending read only after the second tab draws its result.
            peer.sendall(b"R")
            elapsed_ms = round((time.monotonic() - start) * 1000)
            tabs.wait_first_result("first tab resumed, cancelled the socket and exited")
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
