#!/usr/bin/env python3
"""Check the passive TCP broker against an isolated QEMU host peer."""
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile

from context_menu_test import wait
from tcp_server_ipv4_test import read_exact


def run(iso, seed, cpus):
    with tempfile.TemporaryDirectory(prefix="kos-tcp-passive-") as work:
        root = Path(work)
        serial, disk = root / "serial.log", root / "disk.img"
        shutil.copyfile(seed, disk)
        config = root / "network.cfg"
        address = "10.0.2.77" if cpus == 1 else "10.0.2.15"
        settings = (f"mode=static\nip={address}\nmask=255.255.255.0\n"
                    "gateway=10.0.2.2\ndns=10.0.2.2\n") if cpus == 1 else "mode=dhcp\n"
        config.write_text("ifname=eth0\n" + settings, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            port = reservation.getsockname()[1]
        args = [
            "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-drive",
            f"file={disk},format=raw,if=ide,snapshot=on",
            "-display", "none", "-monitor", "none", "-serial", f"file:{serial}",
            "-netdev", f"user,id=inet,restrict=on,hostfwd=tcp:127.0.0.1:{port}-{address}:19010",
            "-device", "e1000,netdev=inet,mac=52:54:00:12:34:56", "-no-reboot",
        ]

        def log():
            return serial.read_text(errors="replace") if serial.exists() else ""

        with subprocess.Popen(args) as vm:
            def marker(text, count=1):
                def available():
                    capture = log()
                    if vm.poll() is not None or "NET234 PASSIVE FAIL" in capture:
                        raise RuntimeError("The kernel passive mailbox fixture failed")
                    return capture.count(text) >= count
                wait(available, text, 30)

            def connect():
                return socket.create_connection(("127.0.0.1", port), timeout=8)

            def closed(peer, why):
                try:
                    if peer.recv(1):
                        raise RuntimeError(f"Burst connection still served after {why}")
                except ConnectionResetError:
                    pass

            try:
                marker("NET234 PASSIVE READY")
                with connect() as expired:
                    marker("NET234 PASSIVE QUEUED")
                    marker("NET234 PASSIVE BACKLOG EXPIRED")
                    closed(expired, "backlog deadline")

                with connect() as peer:
                    marker("NET234 PASSIVE QUEUED", 2)
                    peer.sendall(bytes(range(40, 44)))
                    marker("NET234 PASSIVE EARLY DATA")
                    with connect() as extra:
                        marker("NET234 PASSIVE BACKLOG FULL")
                        closed(extra, "full backlog")
                    if read_exact(peer, 4) != bytes(range(90, 94)):
                        raise RuntimeError("Wrong reply from the accepted stream")

                    with connect() as standby:
                        marker("NET234 PASSIVE QUEUED", 3)
                        peer.sendall(b"X")
                        marker("NET234 PASSIVE PASS")
                        closed(peer, "owner exit")
                        closed(standby, "owner exit before accept")
                print(f"TCP passive mailbox: PASS ({cpus} vCPU, backlog expiry/full, early data, "
                      "ownership, queued and active cleanup, rebind, cancel)")
            except Exception:
                print(log()[-9000:], file=sys.stderr)
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=10)


if __name__ == "__main__":
    iso, seed = [Path(s).resolve(strict=True) for s in sys.argv[1:]]
    for cpus in (1, 4):
        run(iso, seed, cpus)
