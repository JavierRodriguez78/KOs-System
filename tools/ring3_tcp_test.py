#!/usr/bin/env python3
"""Prove concurrent sockets from two protected processes against loopback-only peers."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import run


def recv_exact(sock, count):
    data = bytearray()
    while len(data) < count:
        more = sock.recv(count - len(data))
        if not more:
            raise RuntimeError("TCP fixture disconnected before completing its message")
        data.extend(more)
    return bytes(data)


def exchange(listeners):
    with ExitStack() as stack:
        peers = [stack.enter_context(x.accept()[0]) for x in listeners]
        handles = []
        for i, peer in enumerate(peers):
            peer.settimeout(15)
            data = recv_exact(peer, 8)
            if data[4:] != bytes(range(1 + i * 16, 5 + i * 16)):
                raise RuntimeError("TCP payload arrived at the wrong peer")
            handles.append(data[:4])
        if handles[0] == handles[1] or bytes(4) in handles:
            raise RuntimeError("Expected distinct socket handles for each Ring 3 owner")
        # No process gets its reply until both have connected and written.
        for i, peer in enumerate(peers):
            peer.sendall(handles[1 - i] + bytes(range(121 + i * 16, 125 + i * 16)))
        # Neither owner can close before both have attempted cross-owner access
        # while the opposite socket is still open.
        for peer in peers:
            if recv_exact(peer, 1) != bytes([42]):
                raise RuntimeError("Missing isolation check acknowledgment")
        for peer in peers:
            peer.sendall(bytes([43]))


class Probe:
    def __init__(self, listeners, exchange_result, cpus):
        self.listeners = listeners
        self.exchange_result = exchange_result
        self.cpus = cpus

    def prepare(self, disk, temp):
        self.vga = temp / "tcp.bin"
        config = temp / "network.cfg"
        mode = ("mode=dhcp\n" if self.cpus == 4 else
                "mode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
                "gateway=10.0.2.2\ndns=10.0.2.2\n")
        config.write_text("ifname=eth0\n" + mode, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)

    def qemu_args(self, _temp):
        forwards = ",".join(
            f"guestfwd=tcp:10.0.2.100:{19000 + i}-tcp:127.0.0.1:{sock.getsockname()[1]}"
            for i, sock in enumerate(self.listeners)
        )
        return ["-netdev", f"user,id=tcp,restrict=on,{forwards}",
                "-device", "e1000,netdev=tcp,mac=52:54:00:12:34:56"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def expect(command, marker):
            type_text("clear")
            key("ret")
            wait(lambda: marker not in screen(), "clear prior checkpoint")
            type_text(command)
            key("ret")
            def settled():
                display = screen()
                if "Ring 3 TCP pair FAIL" in display:
                    raise RuntimeError(display)
                return display if marker in display else None
            try:
                return wait(settled, marker, 28)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err

        display = expect("runuser probe-tcp-pair", "Ring 3 TCP pair PASS")
        if "TCP stream 0 PASS" not in display or "TCP stream 1 PASS" not in display:
            raise RuntimeError(display)
        self.exchange_result.result(timeout=3)
        expect("runuser tcp-ungranted", "TCP capability denial PASS")
        for _ in range(3):
            expect("runuser probe-tcp-abandon", "TCP exit cleanup queued")
        expect("runuser probe-tcp-cancel", "TCP cancel PASS")
        expect("runuser probe-tcp-timeout", "TCP timeout PASS")


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with ExitStack() as cleanup:
            temp = Path(cleanup.enter_context(tempfile.TemporaryDirectory(prefix="kos-ring3-tcp-")))
            listeners = [cleanup.enter_context(socket.socket()) for _ in range(2)]
            for listener in listeners:
                listener.bind(("127.0.0.1", 0))
                listener.listen(1)
                listener.settimeout(50)
            pool = cleanup.enter_context(ThreadPoolExecutor(max_workers=1))
            result = pool.submit(exchange, listeners)
            run(iso, seed, False, temp, scenario=Probe(listeners, result, cpus))
            result.result(timeout=3)
        print(f"Ring 3 TCP: PASS ({cpus} vCPU, two processes, isolation, exit cleanup, cancel, timeout)", flush=True)
