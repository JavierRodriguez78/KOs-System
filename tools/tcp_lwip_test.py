#!/usr/bin/env python3
"""Exercise the raw TCP/IPv4 bridge to loopback-only host peers."""
from pathlib import Path
import shutil
from contextlib import ExitStack
import re
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from qemu_accel import selected as selected_accel

SIZE = 64 * 1024
PASS = "NET158 TCP CLIENT PASS (stream, reorder, FIN, timeout, cancel, reconnect)"
FAIL = "NET158 TCP CLIENT FAIL"


def payload(salt, round_no):
    return bytes((i * 31 + (i >> 8) + salt + round_no) & 255 for i in range(SIZE))


def exchange(listener, round_no):
    with listener.accept()[0] as peer:
        peer.settimeout(35)
        request = bytearray()
        while len(request) < SIZE:
            chunk = peer.recv(min(607, SIZE - len(request)))
            if not chunk:
                raise RuntimeError("TCP request closed early")
            request.extend(chunk)
        if request != payload(19, round_no):
            raise RuntimeError(f"TCP request bytes do not match in round {round_no}")
        reply = payload(83, round_no)
        peer.sendall(reply)
        # guestfwd uses a host character backend, not an end-to-end TCP
        # socket. The guest verifies its FIN in the IPv4 transmit callback.


def exchange_mailboxes(listeners):
    # Withhold both replies until BOTH peers have sent data: a sequential
    # guest controller cannot satisfy this barrier.
    with ExitStack() as cleanup:
        peers = [cleanup.enter_context(listener.accept()[0]) for listener in listeners]
        for i, peer in enumerate(peers):
            peer.settimeout(15)
            request = bytearray()
            while len(request) < 4:
                chunk = peer.recv(4 - len(request))
                if not chunk:
                    raise RuntimeError("Mailbox request closed early")
                request.extend(chunk)
            if request != bytes(range(1 + i * 16, 5 + i * 16)):
                raise RuntimeError("Mailbox request differs from its assigned peer")
        for i, peer in enumerate(peers):
            peer.sendall(bytes(range(121 + i * 16, 125 + i * 16)))


def memory_result(log):
    expected = {"heap-bytes", "tcp-pcb", "tcp-seg", "pbuf-pool", "pbuf-header"}
    rows = re.findall(r"^NET158 TCP MEMORY ([a-z-]+) baseline=(\d+) used=(\d+) peak=(\d+) cap=(\d+)$",
                      log, re.MULTILINE)
    if len(rows) != len(expected) or {row[0] for row in rows} != expected:
        raise RuntimeError("Missing or repeated TCP memory counters")
    for name, baseline, used, peak, cap in rows:
        base, current, high, capacity = map(int, (baseline, used, peak, cap))
        if current != base or not 0 <= base <= high <= capacity:
            raise RuntimeError(f"TCP {name} did not return to baseline or exceeded capacity")
        if name != "pbuf-header" and high == base:
            raise RuntimeError(f"TCP {name} was not exercised")
        print(f"TCP memory {name}: baseline={base} used={current} peak={high} cap={capacity}")
    fixed = re.findall(r"^NET158 TCP MEMORY fixed client=(\d+) queue=(\d+)$", log, re.MULTILINE)
    if len(fixed) != 1 or not all(int(n) > 0 for n in fixed[0]):
        raise RuntimeError("Missing fixed TCP storage measurement")
    print(f"TCP fixed storage: client={fixed[0][0]} B queue={fixed[0][1]} B")


def run(iso, seed, cpus, dhcp=False, mailbox=False, memory=False):
    with tempfile.TemporaryDirectory(prefix="kos-lwip-tcp-") as directory:
        root = Path(directory)
        serial, disk = root / "serial.log", root / "disk.img"
        shutil.copyfile(seed, disk)
        config = root / "network.cfg"
        profile = ("mode=dhcp\n" if dhcp else
                   "mode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
                   "gateway=10.0.2.2\ndns=10.0.2.2\n")
        config.write_text("ifname=eth0\n" + profile, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"],
                       check=True)
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as first, \
             socket.socket(socket.AF_INET, socket.SOCK_STREAM) as second:
            listeners = (first, second)
            for listener in listeners:
                listener.bind(("127.0.0.1", 0))
                listener.listen(1)
                listener.settimeout(45)
            forwards = ",".join(
                f"guestfwd=tcp:10.0.2.100:{19000 + i}-tcp:127.0.0.1:{sock.getsockname()[1]}"
                for i, sock in enumerate(listeners)
            )
            args = [
                "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", str(cpus),
                "-boot", "d", "-cdrom", str(iso), "-drive",
                f"file={disk},format=raw,if=ide,snapshot=on",
                "-display", "none", "-monitor", "none", "-serial", f"file:{serial}",
                "-netdev", f"user,id=inet,restrict=on,{forwards}",
                "-device", "e1000,netdev=inet,mac=52:54:00:12:34:56", "-no-reboot",
            ]
            with subprocess.Popen(args) as vm:
                def read_log():
                    return serial.read_text(errors="replace") if serial.exists() else ""

                try:
                    if mailbox:
                        exchange_mailboxes(listeners)
                    else:
                        for round_no, listener in enumerate(listeners):
                            exchange(listener, round_no)
                    limit = time.monotonic() + (155 if memory else 10)
                    while time.monotonic() < limit and vm.poll() is None:
                        log = read_log()
                        if mailbox and "TCP MAILBOX WORKER PASS" in log:
                            print(f"TCP mailbox worker: PASS ({cpus} vCPU, concurrent private sessions, cancellation and timeout)")
                            return
                        if FAIL in log or "TCP MAILBOX WORKER FAIL" in log or "NET158 TCP MEMORY FAIL" in log:
                            break
                        if PASS in log:
                            dropped = "NET158 TCP PAYLOAD DROPPED"
                            retried = "NET158 TCP PAYLOAD RETRANSMITTED"
                            if (log.count(dropped) != 1 or log.count(retried) != 1
                                    or log.index(dropped) >= log.index(retried)):
                                raise RuntimeError("guest did not retransmit the dropped data segment")
                            if log.count("NET158 TCP DUPLICATE DELIVERED") != 1:
                                raise RuntimeError("guest did not demonstrate deterministic segment duplication")
                            if log.count("NET158 TCP ZERO WINDOW OBSERVED") != len(listeners):
                                raise RuntimeError("guest did not demonstrate both closed receive windows")
                            if log.count("NET158 TCP CLEANUP REUSED") != 1:
                                raise RuntimeError("guest did not demonstrate repeated timeout/cancel reuse")
                            if dhcp and "NetworkManager: DHCP lease from" not in log:
                                raise RuntimeError("DHCP did not issue a lease")
                            if memory:
                                if "NET158 TCP MEMORY PASS" not in log:
                                    time.sleep(0.1)
                                    continue
                                memory_result(log)
                            mode = "DHCP" if dhcp else "static"
                            print(f"lwIP TCP/IPv4: PASS ({cpus} vCPU, {mode}, 64 KiB each way per stream, zero-window recovery, repeated timeout/cancel, reorder, duplicate, FIN, reconnect, lost SYN and data segment retransmitted)")
                            return
                        time.sleep(0.1)
                    raise RuntimeError("guest did not confirm both connections")
                except Exception:
                    print(read_log()[-8500:], file=sys.stderr)
                    raise
                finally:
                    if vm.poll() is None:
                        vm.terminate()
                        vm.wait(timeout=10)


if __name__ == "__main__":
    for cpus in (1, 4):
        run(Path(sys.argv[1]).resolve(strict=True), Path(sys.argv[2]).resolve(strict=True), cpus, dhcp=cpus == 4, mailbox="--mailbox" in sys.argv[3:],
            memory="--memory" in sys.argv[3:])
