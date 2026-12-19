#!/usr/bin/env python3
"""Exercise the raw TCP/IPv4 bridge to one loopback-only host peer."""
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time

REQUEST = b"KOs TCP request"
REPLY = b"TCP fixture reply"
PASS = "NET232 TCP PROBE PASS (data, SYN retransmission)"
FAIL = "NET232 TCP PROBE FAIL"


def run(iso, seed, cpus, dhcp=False):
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
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            listener.settimeout(45)
            port = listener.getsockname()[1]
            args = [
                "qemu-system-i386", "-accel", "tcg", "-m", "256", "-smp", str(cpus),
                "-boot", "d", "-cdrom", str(iso), "-drive",
                f"file={disk},format=raw,if=ide,snapshot=on",
                "-display", "none", "-monitor", "none", "-serial", f"file:{serial}",
                "-netdev", f"user,id=inet,restrict=on,guestfwd=tcp:10.0.2.100:19000-tcp:127.0.0.1:{port}",
                "-device", "e1000,netdev=inet,mac=52:54:00:12:34:56", "-no-reboot",
            ]
            with subprocess.Popen(args) as vm:
                def read_log():
                    return serial.read_text(errors="replace") if serial.exists() else ""

                try:
                    with listener.accept()[0] as peer:
                        peer.settimeout(45)
                        data = bytearray()
                        while len(data) < len(REQUEST):
                            chunk = peer.recv(len(REQUEST) - len(data))
                            if not chunk:
                                break
                            data.extend(chunk)
                        if data != REQUEST:
                            raise RuntimeError(f"unexpected TCP request: {bytes(data)!r}")
                        # Explicit small writes exercise stream semantics.
                        peer.sendall(REPLY[:4])
                        time.sleep(0.10)
                        peer.sendall(REPLY[4:])
                        limit = time.monotonic() + 10
                        while time.monotonic() < limit and vm.poll() is None:
                            log = read_log()
                            if FAIL in log:
                                break
                            if PASS in log:
                                if dhcp and "NetworkManager: DHCP lease from" not in log:
                                    raise RuntimeError("DHCP did not issue a lease")
                                mode = "DHCP" if dhcp else "static"
                                print(f"lwIP TCP/IPv4: PASS ({cpus} vCPU, {mode}, data, lost SYN retried)")
                                return
                            time.sleep(0.1)
                        raise RuntimeError("guest did not confirm the response and retry")
                except Exception:
                    print(read_log()[-8500:], file=sys.stderr)
                    raise
                finally:
                    if vm.poll() is None:
                        vm.terminate()
                        vm.wait(timeout=10)


if __name__ == "__main__":
    for cpus in (1, 4):
        run(Path(sys.argv[1]).resolve(strict=True), Path(sys.argv[2]).resolve(strict=True), cpus, dhcp=cpus == 4)
