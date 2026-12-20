#!/usr/bin/env python3
"""Exercise real inbound TCP over a private QEMU e1000 network."""
from contextlib import ExitStack
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from qemu_accel import selected as selected_accel
from context_menu_test import wait


def read_exact(sock, size):
    data = bytearray()
    while len(data) < size:
        chunk = sock.recv(size - len(data))
        if not chunk:
            raise RuntimeError("TCP echo ended before all expected bytes arrived")
        data.extend(chunk)
    return bytes(data)


def payload(salt, size):
    return bytes((i * 13 + (i >> 8) + salt) & 255 for i in range(size))


def run(iso, seed, cpus):
    with tempfile.TemporaryDirectory(prefix="kos-tcp-server-") as work:
        root = Path(work)
        serial, disk = root / "serial.log", root / "disk.img"
        shutil.copyfile(seed, disk)
        config = root / "network.cfg"
        static = cpus == 1
        address = "10.0.2.77" if static else "10.0.2.15"
        profile = (f"mode=static\nip={address}\nmask=255.255.255.0\n"
                   "gateway=10.0.2.2\ndns=10.0.2.2\n") if static else "mode=dhcp\n"
        config.write_text("ifname=eth0\n" + profile, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        args = [
            "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-drive",
            f"file={disk},format=raw,if=ide,snapshot=on",
            "-display", "none", "-monitor", "none", "-serial", f"file:{serial}",
            "-netdev", f"user,id=inet,restrict=on,hostfwd=tcp:127.0.0.1:{port}-{address}:19010",
            "-device", "e1000,netdev=inet,mac=52:54:00:12:34:56", "-no-reboot",
        ]
        with subprocess.Popen(args) as vm:
            def log():
                return serial.read_text(errors="replace") if serial.exists() else ""

            def marker(text, count=1):
                def available():
                    seen = log()
                    if vm.poll() is not None or "NET234 TCP SERVER FAIL" in seen:
                        raise RuntimeError("The kernel TCP fixture could not start")
                    return seen.count(text) >= count
                wait(available, text, 30)

            def connect():
                return socket.create_connection(("127.0.0.1", port), timeout=8)

            try:
                marker("NET234 TCP SERVER READY")
                marker("NET234 TCP BIND IN USE")
                with ExitStack() as cleanup:
                    peers = [cleanup.enter_context(connect()) for _ in range(2)]
                    for i, peer in enumerate(peers):
                        first = payload(i + 1, 287)
                        peer.sendall(first)
                        if read_exact(peer, len(first)) != first:
                            raise RuntimeError("Echo from the wrong active connection")
                    marker("NET234 TCP ACCEPT", 2)
                    with connect() as third:
                        try:
                            third.sendall(b"third")
                            answer = third.recv(5)
                        except (ConnectionResetError, BrokenPipeError):
                            answer = b""
                        if answer:
                            raise RuntimeError("An over-capacity connection was served")
                    marker("NET234 TCP REJECTED")
                    # Each request waits for its echo before the next round.
                    # 64 distinct payloads per peer exercise many wraps of the
                    # 8-descriptor RX/TX rings, without assuming TCP packet boundaries.
                    start = time.monotonic()
                    for turn in range(64):
                        for i, peer in enumerate(peers):
                            if time.monotonic() - start > 60:
                                raise RuntimeError("Sustained TCP echo exceeded 60 seconds")
                            data = payload(turn * 3 + i * 113, 1024)
                            peer.sendall(data)
                            if read_exact(peer, len(data)) != data:
                                raise RuntimeError(f"TCP echo mismatch on peer {i}, round {turn}")
                    elapsed = time.monotonic() - start
                    print(f"TCP server sustained echo: {cpus} vCPU, "
                          f"64 KiB each way per peer, {elapsed:.2f} s", flush=True)
                    for i, peer in enumerate(peers):
                        last = payload(i + 27, 2048)
                        peer.sendall(last)
                        peer.shutdown(socket.SHUT_WR)
                        if read_exact(peer, len(last)) != last or peer.recv(1):
                            raise RuntimeError("Echo or graceful close failed after peer FIN")
                marker("NET234 TCP CLOSED", 2)
                with connect() as reused:
                    data = payload(99, 517)
                    reused.sendall(data)
                    reused.shutdown(socket.SHUT_WR)
                    if read_exact(reused, len(data)) != data or reused.recv(1):
                        raise RuntimeError("The recycled connection slot did not serve a new peer")
                marker("NET234 TCP ACCEPT", 3)
                marker("NET234 TCP CLOSED", 3)
                with connect() as stalled:
                    marker("NET234 TCP ACCEPT", 4)
                    # No data: a stalled peer must lose its slot, not block
                    # the two-session test service indefinitely.
                    marker("NET234 TCP ABORTED")
                    stalled.settimeout(2)
                    try:
                        if stalled.recv(1):
                            raise RuntimeError("The idle connection should have closed")
                    except ConnectionResetError:
                        pass
                with connect() as after_timeout:
                    after_timeout.sendall(b"ok")
                    after_timeout.shutdown(socket.SHUT_WR)
                    if read_exact(after_timeout, 2) != b"ok" or after_timeout.recv(1):
                        raise RuntimeError("The server did not recover its idle slot")
                marker("NET234 TCP CLOSED", 4)
                print(f"NET234 TCP server: PASS ({cpus} vCPU, {'static' if static else 'DHCP'}, "
                      "bind conflict/rebind, two live peers, excess rejected, FIN, idle timeout, slots reused)", flush=True)
            except Exception:
                print(log()[-9000:], file=sys.stderr)
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=10)


if __name__ == "__main__":
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    for cpus in (1, 4):
        run(iso, seed, cpus)
