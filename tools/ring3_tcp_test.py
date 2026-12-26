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
from threading import Event

sys.dont_write_bytecode = True
from account_test_helpers import create_account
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


def exchange(listeners, start):
    # QEMU opens the host chardev socket at boot, before the guest TCP
    # flow. Start data deadlines only when the shell is ready to launch.
    if not start.wait(90):
        raise RuntimeError("The guest shell did not schedule the TCP probe")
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
    def __init__(self, listeners, exchange_result, start, cpus, ss=False):
        self.listeners = listeners
        self.exchange_result = exchange_result
        self.start = start
        self.cpus = cpus
        self.ss = ss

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
                if self.exchange_result.done():
                    self.exchange_result.result()
                raise RuntimeError(screen()) from err

        if self.ss:
            for name in ("netalpha", "netbeta"):
                create_account(lambda line: (type_text(line), key("ret")), screen, name, 'labpass')
        mode = "probe-tcp-ss-pair" if self.ss else "probe-tcp-pair"
        self.start.set()
        display = expect(f"runuser {mode}", "Ring 3 TCP pair PASS")
        if self.ss:
            first = display.find("TCP stream 0 PASS")
            second = display.find("TCP stream 1 PASS")
            sections = (display[:first], display[first:second])
            for i, section in enumerate(sections):
                if section.count("ESTAB ") != 1 or f"10.0.2.100:{19000 + i} " not in section:
                    raise RuntimeError(f"Wrong ss output for fixture UID {i}: {display}")
        if "TCP stream 0 PASS" not in display or "TCP stream 1 PASS" not in display:
            raise RuntimeError(display)
        self.exchange_result.result(timeout=3)
        if self.ss:
            # The root view is now empty: closing either child must not
            # leave behind an entry tagged with a recycled slot or old UID.
            expect("ss -t", "ss: no visible TCP sockets.")
        expect("runuser tcp-ungranted", "TCP capability denial PASS")
        for _ in range(3):
            expect("runuser probe-tcp-abandon", "TCP exit cleanup queued")
        expect("runuser probe-tcp-cancel", "TCP cancel PASS")
        expect("runuser probe-tcp-timeout", "TCP timeout PASS")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--ss"):
        raise SystemExit("usage: ring3_tcp_test.py <iso> <seed> [--ss]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    ss = len(sys.argv) == 4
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
            start = Event()
            cleanup.callback(start.set)
            result = pool.submit(exchange, listeners, start)
            run(iso, seed, False, temp, scenario=Probe(listeners, result, start, cpus, ss))
            result.result(timeout=3)
        if ss:
            print(f"TCP user ss: PASS ({cpus} vCPU, two live isolated UIDs and no stale rows)", flush=True)
        print(f"Ring 3 TCP: PASS ({cpus} vCPU, two processes, isolation, exit cleanup, cancel, timeout)", flush=True)
