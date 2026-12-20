#!/usr/bin/env python3
"""Check process-exit reclamation of connected TCP sockets on an isolated NIC."""
from contextlib import ExitStack
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
from threading import Event

sys.dont_write_bytecode = True
from context_menu_test import wait
from ring3_tcp_test import recv_exact
from shell_scrollback_test import run

ROUNDS = 6
PEER = "10.0.2.100"
PORT = 19000


def exchange(listener, start):
    if not start.wait(60):
        raise RuntimeError("The guest did not reach its shell")
    with listener.accept()[0] as peer:
        peer.settimeout(15)
        seen = set()
        last = bytes(4)
        for _ in range(ROUNDS):
            handle = recv_exact(peer, 4)
            if handle == bytes(4) or handle in seen:
                raise RuntimeError("A later process reused an old TCP handle value")
            seen.add(handle)
            peer.sendall(last)
            last = handle


def verify_wire(path, address):
    """Read only flags and endpoints from the test NIC's Ethernet capture."""
    opened, reset = set(), set()
    guest, remote = socket.inet_aton(address), socket.inet_aton(PEER)
    with path.open("rb") as capture:
        magic = capture.read(4)
        endian = {b"\xd4\xc3\xb2\xa1": "<", b"\xa1\xb2\xc3\xd4": ">"}.get(magic)
        header = capture.read(20)
        if endian is None or len(header) != 20 or struct.unpack(endian + "I", header[-4:])[0] != 1:
            raise RuntimeError("Expected a complete Ethernet pcap from the fixture")
        while record := capture.read(16):
            if len(record) != 16:
                raise RuntimeError("Truncated pcap record")
            size = struct.unpack(endian + "IIII", record)[2]
            if size > 65536:
                raise RuntimeError("Unexpected packet capture length")
            frame = capture.read(size)
            if len(frame) != size:
                raise RuntimeError("Incomplete captured packet")
            if len(frame) < 54 or frame[12:14] != b"\x08\x00":
                continue
            ip = frame[14:]
            ihl = (ip[0] & 15) * 4
            if (ip[0] >> 4 != 4 or ihl < 20 or len(ip) < ihl + 20 or
                    ip[9] != 6 or ip[12:16] != guest or ip[16:20] != remote):
                continue
            tcp = ip[ihl:]
            local, target = struct.unpack("!HH", tcp[:4])
            if target != PORT:
                continue
            flags = tcp[13]
            if flags & 0x12 == 0x02:
                opened.add(local)
            if flags & 0x04:
                reset.add(local)
    if len(opened) != ROUNDS or reset != opened:
        raise RuntimeError(f"Expected {ROUNDS} guest connections and a RST per exit; got {opened=} {reset=}")


class Probe:
    def __init__(self, listener, start, result, cpus):
        self.port = listener.getsockname()[1]
        self.start, self.result = start, result
        self.address = "10.0.2.15" if cpus == 4 else "10.0.2.77"
        self.static = cpus == 1

    def prepare(self, disk, temp):
        self.vga = temp / "exit.bin"
        self.capture = temp / "exit.pcap"
        config = temp / "network.cfg"
        mode = (f"mode=static\nip={self.address}\nmask=255.255.255.0\n"
                "gateway=10.0.2.2\ndns=10.0.2.2\n") if self.static else "mode=dhcp\n"
        config.write_text("ifname=eth0\n" + mode, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)

    def qemu_args(self, _temp):
        forward = f"guestfwd=tcp:{PEER}:{PORT}-tcp:127.0.0.1:{self.port}"
        return ["-netdev", f"user,id=tcp,restrict=on,{forward}",
                "-device", "e1000,netdev=tcp,mac=52:54:00:12:34:56",
                "-object", f"filter-dump,id=exit-capture,netdev=tcp,file={self.capture}"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        self.start.set()
        for index in range(ROUNDS):
            type_text("clear")
            key("ret")
            wait(lambda: "runuser: exit " not in screen(), "clear last TCP result")
            type_text("runuser probe-tcp-live-exit")
            key("ret")

            def completed():
                display = screen()
                if "runuser: exit " in display and "runuser: exit 0" not in display:
                    raise RuntimeError(display)
                return "TCP live owner exit PASS" in display and "runuser: exit 0" in display

            try:
                wait(completed, f"TCP owner exit {index + 1}", 15)
            except RuntimeError as err:
                if self.result.done():
                    self.result.result()
                raise RuntimeError(screen()) from err
        self.result.result(timeout=3)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with ExitStack() as cleanup:
            temp = Path(cleanup.enter_context(tempfile.TemporaryDirectory(prefix="kos-tcp-live-exit-")))
            listener = cleanup.enter_context(socket.socket())
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            listener.settimeout(25)
            pool = cleanup.enter_context(ThreadPoolExecutor(max_workers=1))
            start = Event()
            cleanup.callback(start.set)
            result = pool.submit(exchange, listener, start)
            probe = Probe(listener, start, result, cpus)
            run(iso, seed, False, temp, scenario=probe)
            verify_wire(probe.capture, probe.address)
        print(f"TCP live exit: PASS ({cpus} vCPU, {ROUNDS} distinct connections, RST and reuse)", flush=True)
