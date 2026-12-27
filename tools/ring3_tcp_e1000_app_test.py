#!/usr/bin/env python3
"""Actual disk ELF32 server, host localhost forward, offline e1000 only."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

from browser_runtime_test import build
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from ring3_tcp_passive_test import Probe, sustained_echo
from shell_scrollback_test import run
from tcp_server_ipv4_test import read_exact

APP = "/home/users/0/s.uelf"


class Application(Probe):
    def __init__(self, binary, cpu, wronglink=False):
        super().__init__(cpu, ss=False, loopback=False)
        self.binary = binary
        self.wronglink = wronglink
        if wronglink:
            self.address = "10.0.2.88"
            self.static = True

    def prepare(self, disk, temp):
        super().prepare(disk, temp)
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir", "-i", disk, folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", disk, folder], check=True)
        subprocess.run(["mcopy", "-i", disk, self.binary, "::" + APP], check=True)

    def exercise(self, _shot, qmp, type_text, key):
        vga = self.temp / "app-server.bin"

        def screen():
            qmp("pmemsave", val=0xb8000, size=4000, filename=str(vga))
            data = vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line):
            type_text(line)
            key("ret")

        def visible(text, seconds=15):
            try:
                wait(lambda: text in screen(), text, seconds)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err

        def completed(marker):
            visible(marker)
            visible("finished with code 0")

        def clear():
            command("clear")
            time.sleep(0.5)
            wait(lambda: "finished with code" not in screen() and "@kos:" in screen(),
                 "fresh prompt after clear", 10)
            time.sleep(0.3)

        command("run-kcc-user " + APP + " deny")
        completed("TCP NO GRANT PASS")
        clear()
        if self.wronglink:
            command("run-tcp-private-server " + APP + " wronglink")
            completed("TCP LINK DENIED PASS")
            print("Private server: non-lab link denied", flush=True)
            return
        command("run-tcp-private-server " + APP + " cancel")
        completed("TCP CANCEL PASS")
        clear()
        command("run-tcp-private-server " + APP + " abandon")
        visible("TCP EXIT READY")
        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as peer:
            peer.sendall(b"Q")
            peer.settimeout(8)
            completed("TCP OWNER EXIT PASS")
            try:
                if peer.recv(1):
                    raise RuntimeError("Unexpected data after owner exited")
            except ConnectionResetError:
                pass
        clear()
        # A fresh process must reclaim the listener after owner exit.
        command("run-tcp-private-server " + APP + " server")
        for session in range(2):
            visible("TCP SECOND READY" if session else "TCP FIRST READY")
            with socket.create_connection(("127.0.0.1", self.port), timeout=5) as peer:
                peer.sendall(b"Q")
                if read_exact(peer, 1) != b"R":
                    raise RuntimeError("Incorrect application response")
                elapsed = sustained_echo(peer)
                peer.settimeout(8)
                peer.sendall(b"S")
                if session:
                    peer.shutdown(socket.SHUT_WR)
                try:
                    if peer.recv(1):
                        raise RuntimeError("Unexpected data after closing")
                except ConnectionResetError:
                    if session:
                        raise RuntimeError("Orderly application close reset the peer")
                print(f"Private server exchange {session+1}: 8192 bytes each way, {elapsed:.3f}s", flush=True)
        completed("TCP E1000 APP PASS")
        clear()
        create_account(command, screen, 'netguest', 'labpass')
        visible("User added")
        switch_account(command,screen,"netguest","labpass")
        visible("netguest@kos:")
        command("run-tcp-private-server " + APP + " server")
        visible("root foreground protected shell required")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_tcp_e1000_app_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-e1000-app-") as work:
        binary = Path(work) / "s.uelf"
        build(binary, "tcp_e1000_app_probe.c")
        for cpu in (1, 4):
            os.environ["KOS_QEMU_CPUS"] = str(cpu)
            with tempfile.TemporaryDirectory(prefix="kos-e1000-app-vm-") as vm:
                run(iso, seed, False, Path(vm), scenario=Application(binary, cpu))
            print(f"Private e1000 application: PASS ({cpu} vCPU, {'static' if cpu == 1 else 'DHCP'})", flush=True)
        os.environ["KOS_QEMU_CPUS"] = "1"
        with tempfile.TemporaryDirectory(prefix="kos-e1000-app-wronglink-") as vm:
            run(iso, seed, False, Path(vm), scenario=Application(binary, 1, wronglink=True))
