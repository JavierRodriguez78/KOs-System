#!/usr/bin/env python3
"""Check the real Ring 3 ss command against an isolated live TCP listener."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from shell_scrollback_test import run
from tcp_server_ipv4_test import read_exact


class Probe:
    def __init__(self, port, cpus):
        self.port = port
        self.address = "10.0.2.77" if cpus == 1 else "10.0.2.15"
        self.static = cpus == 1

    def prepare(self, disk, temp):
        self.vga = temp / "ss.bin"
        self.serial = temp / "serial.log"
        config = temp / "network.cfg"
        mode = (f"mode=static\nip={self.address}\nmask=255.255.255.0\n"
                "gateway=10.0.2.2\ndns=10.0.2.2\n") if self.static else "mode=dhcp\n"
        config.write_text("ifname=eth0\n" + mode, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)

    def qemu_args(self, _temp):
        forward = f"hostfwd=tcp:127.0.0.1:{self.port}-{self.address}:19010"
        return ["-netdev", f"user,id=ss,restrict=on,{forward}",
                "-device", "e1000,netdev=ss,mac=52:54:00:12:34:56"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line, marker, prompt):
            type_text("clear")
            key("ret")
            wait(lambda: marker not in screen() or marker == prompt, "clear prior checkpoint")
            type_text(line)
            key("ret")

            def completed():
                result = screen()
                visible_output = result.rsplit(line, 1)[-1]
                if marker in visible_output and prompt in visible_output:
                    return visible_output
                return None

            try:
                return wait(completed, marker, 20)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err

        wait(lambda: "NET234 TCP SERVER READY" in self.serial.read_text(errors="replace"),
             "test TCP listener", 30)
        root = "root@kos:"
        create_account(lambda line: (type_text(line), key("ret")), screen, 'netalpha', 'labpass')
        create_account(lambda line: (type_text(line), key("ret")), screen, 'netbeta', 'labpass')
        listen = f"LISTEN {self.address}:19010 *:*"
        clean = command("ss", listen, root)
        if "ESTAB " in clean:
            raise RuntimeError(clean)

        with socket.create_connection(("127.0.0.1", self.port), timeout=5) as peer:
            def keep_alive():
                peer.sendall(b"K")
                if read_exact(peer, 1) != b"K":
                    raise RuntimeError("The live TCP session stopped responding")

            keep_alive()
            established = f"ESTAB {self.address}:19010 10.0.2.2:"
            display = command("ss -t", established, root)
            if listen not in display:
                raise RuntimeError(display)
            keep_alive()
            only_listen = command("ss -l", listen, root)
            if "ESTAB " in only_listen:
                raise RuntimeError(only_listen)
            for name in ("netalpha", "netbeta"):
                keep_alive()
                prompt = f"{name}@kos:"
                switch_account(lambda line:(type_text(line),key("ret")),screen,name,"labpass")
                private = command("ss -t", "ss: no visible TCP sockets.", prompt)
                if self.address in private or "LISTEN " in private or "ESTAB " in private:
                    raise RuntimeError(private)
                keep_alive()
                switch_account(lambda line:(type_text(line),key("ret")),screen,"root","root")
            keep_alive()
            command("ss -t", established, root)
            peer.shutdown(socket.SHUT_WR)
            if peer.recv(1):
                raise RuntimeError("Unexpected echo data after shutdown")

        wait(lambda: "NET234 TCP CLOSED" in self.serial.read_text(errors="replace"),
             "close in the TCP worker", 10)
        after = command("ss", listen, root)
        if "ESTAB " in after or "CLOSE-WAIT " in after:
            raise RuntimeError(f"Stale connection in ss: {after}")


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        with tempfile.TemporaryDirectory(prefix="kos-tcp-ss-") as directory:
            run(iso, seed, False, Path(directory), scenario=Probe(port, cpus))
        print(f"TCP ss: PASS ({cpus} vCPU, live LISTEN/ESTAB/close, two unprivileged UIDs)", flush=True)
