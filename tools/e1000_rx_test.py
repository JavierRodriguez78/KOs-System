#!/usr/bin/env python3
"""Exercise e1000 RX and TX together on a private QEMU socket."""
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from qemu_accel import selected as selected_accel

MAC = bytes.fromhex("525400123456")
PEER = bytes.fromhex("020000000001")
ETHERTYPE = bytes.fromhex("88b6")  # IEEE local experimental EtherType
COUNT = 103


def frame(seq, reply=False):
    size = 1514 if seq % 2 else 60
    addresses = PEER + MAC if reply else MAC + PEER
    return (addresses + ETHERTYPE + struct.pack("!H", seq)
            + bytes((seq + 31 * i) & 0xFF for i in range(16, size)))


def log_text(serial):
    return serial.read_text(errors="replace") if serial.exists() else ""


def wait_ready(vm, serial):
    limit = time.monotonic() + 55
    while time.monotonic() < limit and vm.poll() is None:
        if "e1000: driver activated with TX/RX rings" in log_text(serial):
            return
        time.sleep(0.05)
    raise RuntimeError("guest e1000 did not start")


def run(iso, seed, cpus):
    with tempfile.TemporaryDirectory(prefix="kos-e1000-rx-") as work:
        serial = Path(work) / "serial.log"
        left, right = socket.socketpair()
        with left, right, subprocess.Popen([
            "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
            "-drive", f"file={seed},format=raw,if=ide,snapshot=on",
            "-serial", f"file:{serial}", "-netdev", f"socket,id=rx,fd={right.fileno()}",
            "-device", "e1000,netdev=rx,mac=52:54:00:12:34:56", "-no-reboot",
        ], pass_fds=(right.fileno(),)) as vm:
            right.close()
            left.settimeout(0.2)
            data = bytearray()

            def receive(deadline):
                while time.monotonic() < deadline:
                    log = log_text(serial)
                    if "NET231 RX PROBE FAIL" in log or vm.poll() is not None:
                        raise RuntimeError("guest probe failed or quit")
                    if len(data) >= 4:
                        size = struct.unpack_from("!I", data)[0]
                        if not 0 < size <= 65536:
                            raise RuntimeError(f"invalid QEMU frame length: {size}")
                        if len(data) >= size + 4:
                            packet = bytes(data[4:4 + size])
                            del data[:4 + size]
                            if packet[12:14] == ETHERTYPE:
                                return packet
                            continue  # other Ethernet traffic (e.g. ARP)
                    try:
                        chunk = left.recv(65536)
                    except TimeoutError:
                        continue
                    if not chunk:
                        raise RuntimeError("QEMU closed the network socket")
                    data.extend(chunk)
                return None

            try:
                wait_ready(vm, serial)
                # Fill all seven usable descriptors before the test guest starts
                # consuming. Continue on the same connection for many ring wraps.
                for start, end in [(0, 7)] + [(n, min(n + 4, COUNT)) for n in range(7, COUNT, 4)]:
                    payload = bytearray()
                    for seq in range(start, end):
                        pkt = frame(seq)
                        payload.extend(struct.pack("!I", len(pkt)) + pkt)
                    left.sendall(payload)
                    deadline = time.monotonic() + 15
                    for seq in range(start, end):
                        received = receive(deadline)
                        if received != frame(seq, reply=True):
                            raise RuntimeError(f"frame {seq}: timeout, duplicate or wrong bytes/order")
                if receive(time.monotonic() + 0.6) is not None:
                    raise RuntimeError("unexpected extra reply")
                if "NET231 RX PROBE PASS" not in log_text(serial):
                    raise RuntimeError("guest did not confirm full-ring recovery and clean RX counters")
                print(f"e1000 RX/TX: PASS ({cpus} vCPU, {COUNT} exact frame pairs, full-ring recovery)")
            except Exception:
                print(log_text(serial)[-6500:], file=sys.stderr)
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)


if __name__ == "__main__":
    for cpus in (1, 4):
        run(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), cpus)
