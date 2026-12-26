#!/usr/bin/env python3
"""Real MAC rotations, DHCP RELEASE, fresh ACKs and safe rollback in QEMU;
and, with mode=dhcp but no server (Docker NET=tap), MAC changes that keep
the default address."""
import os
from pathlib import Path
import re
import socket
import struct
import subprocess
import sys
import tempfile
import threading

sys.dont_write_bytecode = True
from context_menu_test import wait
from ring3_trace_fixture import checksum, response, ROUTER_IP, ROUTER_MAC
from shell_scrollback_test import run

ORIGINAL = bytes.fromhex("525400123456")
BROADCAST = b"\xff" * 6
SERVER = ROUTER_IP
LEASE = bytes((10, 0, 2, 15))
MASK = b"\xff\xff\xff\0"
PROMPT = "root@kos:/#"
REUSED = "DHCP did not offer a fresh lease; reused a previous random MAC."


def packet(frame):
    if (len(frame) < 14 + 20 + 8 + 240 or frame[12:14] != b"\x08\x00"
            or frame[14] != 0x45 or frame[23] != 17):
        return None
    sp, dp, length, _ = struct.unpack_from("!HHHH", frame, 34)
    if (sp, dp) not in ((68, 67), (67, 68)):
        return None
    b = frame[42:34+length]
    if len(b) < 240 or b[236:240] != b"\x63\x82\x53\x63":
        return None
    options = {}
    i = 240
    while i < len(b):
        code = b[i]; i += 1
        if code == 255:
            break
        if not code:
            continue
        if i >= len(b) or i + 1 + b[i] > len(b):
            raise AssertionError("truncated DHCP option")
        n = b[i]; i += 1
        options[code] = b[i:i+n]; i += n
    return dict(type=options.get(53, b"\0")[0], mac=b[28:34], xid=b[4:8],
                ciaddr=b[12:16], yiaddr=b[16:20], source=frame[6:12],
                ip_src=frame[26:30], ip_dst=frame[30:34], dst=frame[:6],
                options=options)


def pcap_events(path):
    raw = path.read_bytes()
    if raw[:4] in (b"\xd4\xc3\xb2\xa1", b"\x4d\x3c\xb2\xa1"):
        endian = "<"
    elif raw[:4] in (b"\xa1\xb2\xc3\xd4", b"\xa1\xb2\x3c\x4d"):
        endian = ">"
    else:
        raise AssertionError("unexpected capture format")
    pos = 24
    result = []
    while pos < len(raw):
        assert pos + 16 <= len(raw)
        _, _, n, _ = struct.unpack_from(endian + "IIII", raw, pos)
        pos += 16
        assert pos + n <= len(raw)
        event = packet(raw[pos:pos+n]); pos += n
        if event:
            result.append(event)
    return result


def verify_changes(events, transitions):
    """For each completed transition, verify old lease RELEASE then new ACK."""
    pos = 0

    def take(predicate, what):
        nonlocal pos
        while pos < len(events):
            e = events[pos]; pos += 1
            if predicate(e):
                return e
        raise AssertionError("missing DHCP " + what)

    ack = take(lambda e: e["type"] == 5 and e["mac"] == ORIGINAL, "boot ACK")
    for previous, current in transitions:
        released = take(lambda e: e["type"] == 7 and e["mac"] == previous, "old RELEASE")
        assert released["ciaddr"] == ack["yiaddr"] == released["ip_src"]
        assert released["source"] == previous and released["dst"] != BROADCAST
        assert released["options"][61] == b"\1" + previous
        assert released["options"][54] == released["ip_dst"] == ack["options"][54]
        assert 50 not in released["options"], "RELEASE is not an address request"
        request = take(lambda e: e["type"] == 3 and e["mac"] == current, "new REQUEST")
        ack = take(lambda e: e["type"] == 5 and e["mac"] == current and
                   e["xid"] == request["xid"], "fresh ACK")
        assert ack["yiaddr"] != bytes(4)


class Probe:
    def __init__(self, mode, peer=None):
        self.mode = mode
        self.peer = peer
        self.transitions = []
        self.reused = 0
        self.active = ORIGINAL

    def prepare(self, disk, work):
        self.work = work
        self.capture = work / "mac.pcap"
        cfg = work / "network.cfg"
        cfg.write_text("ifname=eth0\nmode=dhcp\n" if self.mode != "static" else
            "ifname=eth0\nmode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
            "gateway=10.0.2.2\ndns=10.0.2.3\n")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(cfg), "::/etc/network.cfg"], check=True)

    def qemu_args(self, _work):
        netdev = (f"socket,id=maclab,connect=127.0.0.1:{self.peer.port}"
                  if self.peer else "user,id=maclab,restrict=on")
        return ["-netdev", netdev, "-device", "e1000,id=nic0,netdev=maclab,mac=52:54:00:12:34:56",
                "-object", f"filter-dump,id=cap,netdev=maclab,file={self.capture}"]

    def exercise(self, _shot, qmp, type_text, key):
        vga = self.work / "vga.bin"
        def screen():
            qmp("pmemsave", val=0xb8000, size=4000, filename=str(vga))
            data = vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line):
            wait(lambda: screen().rstrip().endswith(PROMPT), "root prompt")
            type_text(line)
            wait(lambda: screen().rstrip().endswith(PROMPT + " " + line), "complete input " + line)
            key("ret")
            wait(lambda: screen().rstrip().endswith(PROMPT), "returned " + line, 30)
            return screen().rsplit(PROMPT + " " + line, 1)[-1]

        def read_mac(out):
            match = re.search(r"Active:\s+([0-9a-f:]{17})", out)
            assert match and "Original: 52:54:00:12:34:56" in out, out
            return bytes.fromhex(match[1].replace(":", ""))

        def rotate(line, fail=False):
            out = command(line)
            old, self.active = self.active, read_mac(out)
            if fail:
                assert self.active == old and "mac: DHCP did not respond" in out, out
            elif line == "mac restore":
                assert self.active == ORIGINAL and "mac:" not in out, out
            else:
                assert self.active != old and self.active != ORIGINAL and self.active[0] & 3 == 2, out
                assert "mac:" not in out, out
                self.reused += REUSED in out
            if self.mode not in ("static", "noserver"):
                self.transitions.append((old, self.active))
            return out

        assert read_mac(command("mac status")) == ORIGINAL
        if self.mode == "noserver":
            # mode=dhcp, but no server answers (Docker NET=tap): the defaults
            # stay through MAC changes, without DHCP, and the network works
            wait(lambda: "DHCP: no answer, using defaults" in (self.work/"serial.log").read_text(
                errors="replace"), "boot without a DHCP server", 30)
            for line in ("mac random", "mac random", "mac restore"):
                rotate(line)
                assert "IPv4: 10.0.2.15" in command("ifconfig")
                assert "Reply from 10.0.2.2" in command("ping -c 1 10.0.2.2")
            return
        if self.mode == "static":
            rotate("mac random"); assert "IPv4: 10.0.2.77" in command("ifconfig")
            rotate("mac restore"); assert "IPv4: 10.0.2.77" in command("ifconfig")
            return

        wait(lambda: "NetworkManager: DHCP lease from" in (self.work/"serial.log").read_text(
            errors="replace"), "boot DHCP lease")
        for _ in range(20 if self.mode == "nat" else 3):
            rotate("mac random")
            assert re.search(r"IPv4: 10\.0\.2\.\d+", command("ifconfig"))
        rotate("mac restore")
        assert "IPv4: 10.0.2.15" in command("ifconfig")
        if self.peer:
            # One-slot server honors RELEASE: fresh identities must all work.
            assert self.reused == 0
            self.peer.allow_new = False
            out = rotate("mac random", fail=True)
            assert "DHCP lease reacquired" in " ".join(out.split()) and "IPv4: 10.0.2.15" in command("ifconfig"), out
            # A server that goes offline, including for the previous MAC:
            # RELEASE may have succeeded. Never announce the old IP without ACK.
            self.peer.offline = True
            out = rotate("mac random", fail=True)
            assert "without an IP" in " ".join(out.split()) and "IPv4: not configured" in command("ifconfig"), out
            self.peer.offline = False
            # The network worker must recover the actual interface identity.
            serial = self.work / "serial.log"
            wait(lambda: "netstack: up, ip: 10.0.2.15" in serial.read_text(
                errors="replace").rsplit("netstack: up, ip: 0.0.0.0", 1)[-1],
                "DHCP recovery after outage", 30)
            assert "IPv4: 10.0.2.15" in command("ifconfig")
            assert "Reply from 10.0.2.2" in command("ping -c 1 10.0.2.2")


class LimitedDhcp:
    """One-address isolated reference server, no Internet/host forwarding."""
    def __init__(self):
        self.listener = socket.socket()
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(55)
        self.port = self.listener.getsockname()[1]
        self.owner = None
        self.allow_new = True
        self.offline = False
        self.error = None
        self.conn = None
        self.done = threading.Event()
        self.thread = threading.Thread(target=self.exchange, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, typ, val, tb):
        self.done.set()
        if self.conn is not None:
            try: self.conn.shutdown(socket.SHUT_RDWR)
            except OSError: pass
        self.listener.close()
        self.thread.join(3)
        if typ is None:
            assert not self.thread.is_alive()
            if self.error: raise self.error

    def exchange(self):
        try:
            self.conn, _ = self.listener.accept()
            with self.conn, self.conn.makefile("rb") as stream:
                while not self.done.is_set():
                    prefix = stream.read(4)
                    if not prefix: break
                    size, = struct.unpack("!I", prefix)
                    assert 14 <= size <= 2048
                    f = stream.read(size)
                    assert len(f) == size
                    answer = self.reply(f)
                    if answer: self.conn.sendall(struct.pack("!I", len(answer)) + answer)
        except (OSError, ValueError, AssertionError, struct.error) as error:
            if not self.done.is_set():
                self.error = error

    def reply(self, frame):
        e = packet(frame)
        if not e:
            return response(frame, [], ping=True)
        client, typ = e["mac"], e["type"]
        if typ == 7:
            if client == self.owner and e["ciaddr"] == LEASE and e["options"].get(54) == SERVER:
                self.owner = None
            return None
        if (self.offline or (not self.allow_new and client != ORIGINAL)
                or self.owner not in (None, client)):
            return None
        if typ not in (1, 3):
            return None
        if typ == 3:
            assert e["options"].get(50) == LEASE and e["options"].get(54) == SERVER
            self.owner = client
        b = bytearray(300)
        b[0:3] = bytes((2, 1, 6)); b[4:8] = e["xid"]; b[16:20] = LEASE
        b[20:24] = SERVER; b[28:34] = client; b[236:240] = b"\x63\x82\x53\x63"
        opts = bytes((53,1,2 if typ==1 else 5,54,4))+SERVER+bytes((1,4))+MASK+bytes((3,4))+SERVER+bytes((6,4))+SERVER+bytes((51,4))+struct.pack("!I",3600)+b"\xff"
        b[240:240+len(opts)] = opts
        udp = struct.pack("!HHHH", 67, 68, 8+len(b), 0) + b
        ip = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20+len(udp), 1, 0, 64, 17, 0,
                         SERVER, BROADCAST[:4])
        ip = ip[:10]+struct.pack("!H",checksum(ip))+ip[12:]
        return BROADCAST + ROUTER_MAC + b"\x08\x00" + ip + udp


def exercise(iso, seed, cpus, mode, peer=None):
    os.environ["KOS_QEMU_CPUS"] = str(cpus)
    with tempfile.TemporaryDirectory(prefix="kos-mac-dhcp-") as work:
        probe = Probe(mode, peer)
        run(iso, seed, False, Path(work), scenario=probe)
        events = pcap_events(probe.capture)
        if mode == "static":
            assert not events, "static MAC changes must not use DHCP"
        elif mode == "noserver":
            # The boot's DISCOVERs only: the MAC changes ask nothing
            assert events and all(e["type"] == 1 and e["mac"] == ORIGINAL for e in events), events
        else:
            verify_changes(events, probe.transitions)
        print(f"MAC DHCP: PASS ({cpus} vCPU, {mode}, {len(probe.transitions)} ACK-verified changes, "
              f"{probe.reused} explicitly reused random identities)", flush=True)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        exercise(iso, seed, cpus, "nat")
    exercise(iso, seed, 1, "static")
    with LimitedDhcp() as peer:
        exercise(iso, seed, 4, "limited", peer)
    with LimitedDhcp() as peer:
        peer.offline = True
        exercise(iso, seed, 1, "noserver", peer)
