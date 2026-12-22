"""Isolated two-hop Ethernet fixture for the Ring 3 traceroute smoke test."""
from contextlib import contextmanager
import errno
import socket
import struct
import threading

ROUTER_IP = socket.inet_aton("10.0.2.2")
TARGET_IP = socket.inet_aton("192.0.2.9")
REMOTE_HOP = socket.inet_aton("198.51.100.1")
ROUTER_MAC = bytes.fromhex("525400120202")


def checksum(data):
    data = data + bytes(len(data) & 1)
    n = sum(int.from_bytes(data[i:i + 2], "big") for i in range(0, len(data), 2))
    while n > 0xFFFF:
        n = (n & 0xFFFF) + (n >> 16)
    return ~n & 0xFFFF


def ipv4_echo_frame(peer_mac, src, dst, payload):
    payload = payload[:2] + struct.pack("!H", checksum(payload)) + payload[4:]
    header = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), 1, 0, 64, 1, 0, src, dst)
    header = header[:10] + struct.pack("!H", checksum(header)) + header[12:]
    return peer_mac + ROUTER_MAC + b"\x08\x00" + header + payload


def geo_answer(query, question, geo_queries):
    # These are documentation IPs and wholly synthetic registration records.
    for prefix, country in ((b"1.100.51.198.", b"ES"), (b"9.2.0.192.", b"US")):
        name = b"".join(bytes([len(label)]) + label for label in
                        (prefix + b"origin.asn.cymru.com").split(b"."))
        if question != name + b"\0\x00\x10\x00\x01":
            continue
        geo_queries.append(country.decode())
        txt = b"64500 | test | " + country + b" | test | 2026-01-01"
        return (query[:2] + bytes.fromhex("81800001000100000000") + question +
                bytes.fromhex("c00c001000010000003c") + struct.pack("!H", len(txt) + 1) +
                bytes([len(txt)]) + txt)
    return None


def dns_answer(query, geo_queries=None):
    if len(query) < 17 or query[4:12] != bytes.fromhex("0001000000000000"):
        return None
    question = query[12:]
    if question in (b"\x05route\x04test\x00\x00\x01\x00\x01",
                    b"\x06target\x04test\x00\x00\x01\x00\x01"):
        return (query[:2] + bytes.fromhex("81800001000100000000") + question +
                bytes.fromhex("c00c000100010000003c0004") + TARGET_IP)
    if question == b"\x07missing\x04test\x00\x00\x01\x00\x01":
        return query[:2] + bytes.fromhex("81830001000000000000") + question
    aliases = {
        b"\x05alias\x04test\x00\x00\x01\x00\x01": b"\x06target\x04test\x00",
        b"\x07blocked\x04test\x00\x00\x01\x00\x01": b"\x07outside\x07invalid\x00",
    }
    if question in aliases:
        target = aliases[question]
        record = bytes.fromhex("c00c000500010000003c") + struct.pack("!H", len(target)) + target
        return query[:2] + bytes.fromhex("81800001000100000000") + question + record
    if question == b"\x09truncated\x04test\x00\x00\x01\x00\x01":
        return query[:2] + bytes.fromhex("83800001000000000000") + question
    return geo_answer(query, question, geo_queries) if geo_queries is not None else None


def response(frame, hops, nat=False, geo_queries=None, ping=False, dns_queries=None,
             dns_reply_gate=None):
    if len(frame) < 14:
        return None
    peer_mac, ethertype = frame[6:12], frame[12:14]
    packet = frame[14:]
    if ethertype == b"\x08\x06" and len(packet) >= 28:
        if packet[6:8] == b"\x00\x01" and packet[24:28] == ROUTER_IP:
            return (peer_mac + ROUTER_MAC + ethertype + packet[:6] + b"\x00\x02" +
                    ROUTER_MAC + ROUTER_IP + peer_mac + packet[14:18]).ljust(60, b"\x00")
    if ethertype != b"\x08\x00" or len(packet) < 28 or packet[0] != 0x45:
        return None
    length = int.from_bytes(packet[2:4], "big")
    if length < 28 or length > len(packet):
        return None
    if packet[9] == 17 and packet[16:20] == ROUTER_IP:
        source, port, size, _ = struct.unpack("!HHHH", packet[20:28])
        if port != 53 or size != length - 20:
            return None
        if dns_queries is not None:
            dns_queries.append(packet[40:length])
        answer = dns_answer(packet[28:length], geo_queries)
        if answer is None:
            return None
        if dns_reply_gate is not None and not dns_reply_gate(packet[40:length]):
            return None
        udp = struct.pack("!HHHH", 53, source, len(answer) + 8, 0) + answer
        header = struct.pack("!BBHHHBBH4s4s", 0x45, 0, len(udp) + 20, 1, 0, 64, 17, 0,
                             ROUTER_IP, packet[12:16])
        header = header[:10] + struct.pack("!H", checksum(header)) + header[12:]
        return peer_mac + ROUTER_MAC + ethertype + header + udp
    if ping and packet[9] == 1 and packet[16:20] in (ROUTER_IP, TARGET_IP):
        echo = packet[20:length]
        if echo[:2] == b"\x08\x00":
            hops.append(packet[16:20])
            return ipv4_echo_frame(peer_mac, packet[16:20], packet[12:16], bytes(4) + echo[4:])
    if packet[16:20] != TARGET_IP:
        return None
    if packet[9] == 17 and nat:
        sport, port, size, _ = struct.unpack("!HHHH", packet[20:28])
        ttl = packet[8]
        if not (49152 <= sport <= 65535 and port == 33433 + ttl and size == length - 20):
            raise ValueError("unexpected traceroute UDP tuple")
        hops.append((17, ttl))
        if ttl == 1:
            return ipv4_echo_frame(peer_mac, REMOTE_HOP, packet[12:16], b"\x0b" + bytes(7) + packet[:28])
        if ttl == 2:
            return ipv4_echo_frame(peer_mac, TARGET_IP, packet[12:16], b"\x03\x03" + bytes(6) + packet[:28])
        return None
    if packet[9] != 1:
        return None
    echo = packet[20:length]
    if echo[:2] != b"\x08\x00":
        return None
    ttl = packet[8]
    hops.append((1, ttl) if nat else ttl)
    if ttl == 1 and nat:
        return ipv4_echo_frame(peer_mac, TARGET_IP, packet[12:16], bytes(4) + echo[4:])
    if ttl == 1:
        return ipv4_echo_frame(peer_mac, ROUTER_IP, packet[12:16], b"\x0b" + bytes(7) + packet[:28])
    if ttl == 2:
        return ipv4_echo_frame(peer_mac, TARGET_IP, packet[12:16], bytes(4) + echo[4:])
    return None


@contextmanager
def trace_fixture(nat=False, geo_queries=None, ping=False, dns_queries=None, dns_reply_gate=None,
                  guest_completed=None, frame_override=None):
    # QEMU socket netdev frames the private stream with a 32-bit network-order length.
    host, qemu_socket = socket.socketpair()
    with host, qemu_socket:
        hops, errors = [], []
        closing = threading.Event()

        def exchange():
            try:
                with host.makefile("rb") as stream:
                    while True:
                        prefix = stream.read(4)
                        if not prefix:
                            return
                        size, = struct.unpack("!I", prefix)
                        if not 14 <= size <= 2048:
                            raise ValueError(f"invalid Ethernet frame length: {size}")
                        packet = stream.read(size)
                        if len(packet) != size:
                            raise ValueError("short Ethernet frame")
                        answer = frame_override(packet) if frame_override is not None else None
                        if answer is None:
                            answer = response(packet, hops, nat, geo_queries, ping, dns_queries,
                                              dns_reply_gate)
                        if answer and not closing.is_set():
                            try:
                                host.sendall(struct.pack("!I", len(answer)) + answer)
                            except OSError as error:
                                # A delayed reply may race an intentional VM shutdown.
                                finished = guest_completed is not None and guest_completed.is_set()
                                if error.errno in (errno.EPIPE, errno.ECONNRESET) and (closing.is_set() or finished):
                                    return
                                raise
            except (OSError, ValueError, struct.error) as error:
                errors.append(error)

        worker = threading.Thread(target=exchange, name="trace-ethernet", daemon=True)
        worker.start()
        primary = None
        try:
            yield qemu_socket.fileno(), hops
        except BaseException as error:
            primary = error
            raise
        finally:
            closing.set()
            try:
                host.shutdown(socket.SHUT_RDWR)
            except OSError as error:
                if error.errno != errno.ENOTCONN:
                    errors.append(error)
            worker.join(timeout=3)
            if worker.is_alive():
                errors.append(RuntimeError("trace fixture did not stop"))
            if errors:
                if primary is not None:
                    primary.add_note("Additional Ethernet fixture error during cleanup: "
                                     + "; ".join(repr(error) for error in errors))
                else:
                    raise RuntimeError("trace fixture failed") from errors[0]
