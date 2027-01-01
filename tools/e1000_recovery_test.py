#!/usr/bin/env python3
"""Verify normal link flaps and two watchdog resets without rebooting QEMU."""
import json
import re
from pathlib import Path
import shutil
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
TYPE = bytes.fromhex("88b7")  # local experimental EtherType, test build only


# Only the complete boot CPU-model diagnostic observed in the CI failure may
# interrupt an e1000 link marker. Do not join arbitrary serial lines.
_CPU_BOOT_LOG = ("CPU model weights (boot): the test weights "
                 "(learned file: no-model, previous: no-model)")


def link_event_count(log, state):
    marker = f"e1000: link {state}"
    count = log.count(marker)
    lines = log.split("\n")
    for first, second in zip(lines[:-2], lines[1:-1]):
        if first.endswith(_CPU_BOOT_LOG):
            prefix = first[:-len(_CPU_BOOT_LOG)]
            if prefix and second and prefix + second == marker:
                count += 1
    return count


def test_link_event_count():
    for state in ("down", "up"):
        marker = f"e1000: link {state}"
        assert link_event_count(marker + "\n", state) == 1
        for split in range(1, len(marker)):
            interrupted = marker[:split] + _CPU_BOOT_LOG + "\n" + marker[split:] + "\n"
            assert link_event_count(interrupted, state) == 1
            assert link_event_count(marker + "\n" + interrupted, state) == 2
            assert link_event_count(interrupted[:-1], state) == 0
            assert link_event_count(interrupted.replace(_CPU_BOOT_LOG, "unrelated log"), state) == 0
            assert link_event_count(interrupted.replace("\n", "\n\n", 1), state) == 0
        assert link_event_count(marker[:-1] + "\n", state) == 0
        assert link_event_count(_CPU_BOOT_LOG + "\n" + marker[1:] + "\n", state) == 0
        other = "up" if state == "down" else "down"
        assert link_event_count(f"e1000: link {other}\n", state) == 0
    print("e1000 serial link markers: PASS (complete, interrupted and negative cases)")


class Monitor:
    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(8)
        self.socket.connect(str(path))
        self.stream = self.socket.makefile("rwb")
        json.loads(self.stream.readline())
        self.run("qmp_capabilities")

    def run(self, cmd, **args):
        self.stream.write(json.dumps({"execute": cmd, "arguments": args}).encode() + b"\n")
        self.stream.flush()
        while line := self.stream.readline():
            reply = json.loads(line)
            if "error" in reply:
                raise RuntimeError(reply["error"])
            if "return" in reply:
                return reply["return"]
        raise RuntimeError("QMP closed")

    def close(self):
        self.stream.close()
        self.socket.close()

    def link(self, up):
        self.run("set_link", name="nic0", up=up)


def wait_until(fn, what, timeout=30):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if fn():
            return
        time.sleep(0.025)
    raise RuntimeError(f"timeout waiting for {what}")


class Peer:
    def __init__(self, sock):
        self.socket = sock
        sock.settimeout(0.2)
        self.incoming = bytearray()

    def transmit(self, seq):
        length = 1514 if seq % 2 else 60
        body = TYPE + struct.pack("!H", seq) + bytes((seq + 31 * i) & 255
                                                   for i in range(16, length))
        self.socket.sendall(struct.pack("!I", length) + MAC + PEER + body)
        return PEER + MAC + body

    def recv(self, predicate, timeout=10):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if len(self.incoming) >= 4:
                length = struct.unpack_from("!I", self.incoming)[0]
                if not 0 < length <= 65536:
                    raise RuntimeError("invalid QEMU Ethernet record")
                if len(self.incoming) >= length + 4:
                    frame = bytes(self.incoming[4:length + 4])
                    del self.incoming[:length + 4]
                    if predicate(frame):
                        return frame
                    continue
            try:
                chunk = self.socket.recv(65536)
                if not chunk:
                    raise RuntimeError("QEMU link closed")
                self.incoming.extend(chunk)
            except TimeoutError:
                continue
        raise RuntimeError("no matching Ethernet frame after recovery")

    def exchange(self, start, count):
        for seq in range(start, start + count):
            expected = self.transmit(seq)
            if self.recv(lambda f: f[12:14] == TYPE) != expected:
                raise RuntimeError(f"wrong bytes or reorder for frame {seq}")


def run(iso, seed, cpus, dhcp=False):
    with tempfile.TemporaryDirectory(prefix="kos-e1000-link-") as work:
        root = Path(work)
        serial, qmp, disk = (root / n for n in ("serial.log", "qmp.sock", "disk.img"))
        shutil.copyfile(seed, disk)
        cfg = root / "network.cfg"
        cfg.write_text("ifname=eth0\n" + ("mode=dhcp\n" if dhcp else
            "mode=static\nip=10.0.2.77\nmask=255.255.255.0\ngateway=10.0.2.2\ndns=10.0.2.2\n"),
            encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(cfg), "::/etc/network.cfg"],
                       check=True)

        def log():
            return serial.read_text(errors="replace") if serial.exists() else ""

        left, right = socket.socketpair()
        netdev = "user,id=net,restrict=on" if dhcp else f"socket,id=net,fd={right.fileno()}"
        with left, right, subprocess.Popen([
            "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-drive",
            f"file={disk},format=raw,if=ide,snapshot=on", "-display", "none",
            "-monitor", "none", "-serial", f"file:{serial}",
            "-qmp", f"unix:{qmp},server=on,wait=off", "-netdev", netdev,
            "-device", "e1000,id=nic0,netdev=net,mac=52:54:00:12:34:56", "-no-reboot",
        ], pass_fds=() if dhcp else (right.fileno(),)) as vm:
            right.close()
            monitor = None
            try:
                wait_until(qmp.exists, "QMP socket")
                monitor = Monitor(qmp)
                wait_until(lambda: "NetworkManager: worker thread" in log(), "network worker", 55)
                if dhcp:
                    wait_until(lambda: "NetworkManager: DHCP lease from" in log(), "first DHCP lease")
                    monitor.link(False)
                    wait_until(lambda: link_event_count(log(), "down") > 0, "lost link")
                    monitor.link(True)
                    wait_until(lambda: log().count("NetworkManager: DHCP lease from") >= 2,
                               "fresh DHCP lease after link up")
                    print(f"e1000: PASS ({cpus} vCPU, DHCP reacquired after link flap)")
                    return

                peer = Peer(left)
                peer.exchange(0, 20)
                # Send a burst just before unplugging. Those in-flight packets
                # may be lost, but no stale payload may appear after reconnect.
                for seq in range(32, 36):
                    peer.transmit(seq)
                monitor.link(False)
                wait_until(lambda: link_event_count(log(), "down") > 0, "lost link")
                monitor.link(True)
                wait_until(lambda: link_event_count(log(), "up") > 0, "restored link")
                arp_ip = bytes((10, 0, 2, 77))
                peer.recv(lambda f: f[12:14] == b"\x08\x06" and f[28:32] == arp_ip
                          and f[38:42] == arp_ip)
                peer.exchange(50, 20)
                canceled = 0
                for attempt in (1, 2):
                    peer.transmit(0x7f)
                    wait_until(lambda: log().count("e1000: DMA recovery complete") >= attempt,
                               f"watchdog reset {attempt}", 20)
                    wait_until(lambda: link_event_count(log(), "up") >= attempt + 1,
                               f"link after watchdog reset {attempt}", 20)
                    m = re.search(rf"resets={attempt} canceled=(\d+)", log())
                    total = int(m.group(1)) if m else 0
                    # Background ARP/DNS can enqueue behind the withheld
                    # frame; at most seven descriptors were ever outstanding.
                    if not 1 <= total - canceled <= 7:
                        raise RuntimeError("bad discarded-descriptor accounting")
                    canceled = total
                    peer.exchange(70 + 20 * (attempt - 1), 20)
                if "DMA recovery failed" in log():
                    raise RuntimeError("unexpected recovery failure")
                print(f"e1000: PASS ({cpus} vCPU, link under load, static IP retained, two watchdog resets)")
            except Exception:
                print(log()[-9000:], file=sys.stderr)
                raise
            finally:
                if monitor:
                    monitor.close()
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)


if __name__ == "__main__":
    test_link_event_count()
    if sys.argv[1:] == ["--self-test"]:
        raise SystemExit(0)
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    run(iso, seed, 1)
    run(iso, seed, 4)
    run(iso, seed, 4, dhcp=True)
