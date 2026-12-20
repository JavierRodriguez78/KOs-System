#!/usr/bin/env python3
"""Verify the guest TX DMA probe on a private socket, with no host network route."""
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
COUNT = 12 * 7 + 1


def expected(seq):
    size = 1514 if seq % 2 else 60
    return (PEER + MAC + bytes.fromhex("88b5") + struct.pack("!H", seq)
            + bytes((seq + 31 * i) & 0xFF for i in range(16, size)))


def run(iso, cpus):
    with tempfile.TemporaryDirectory(prefix="kos-e1000-tx-") as work:
        serial = Path(work) / "serial.log"
        left, right = socket.socketpair()
        with left, right, subprocess.Popen([
            "qemu-system-i386", "-accel", selected_accel(), "-m", "256", "-smp", str(cpus),
            "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
            "-serial", f"file:{serial}", "-netdev", f"socket,id=tx,fd={right.fileno()}",
            "-device", "e1000,netdev=tx,mac=52:54:00:12:34:56", "-no-reboot",
        ], pass_fds=(right.fileno(),)) as vm:
            right.close()
            left.settimeout(0.20)
            data = bytearray()
            frames = []
            try:
                limit = time.monotonic() + 40
                while time.monotonic() < limit and vm.poll() is None:
                    try:
                        chunk = left.recv(65536)
                        if not chunk:
                            break
                        data.extend(chunk)
                    except TimeoutError:
                        chunk = None
                    while len(data) >= 4:
                        size = struct.unpack_from("!I", data)[0]
                        assert 0 < size <= 65536, f"invalid QEMU frame length {size}"
                        if len(data) < size + 4:
                            break
                        frame = bytes(data[4:4 + size])
                        del data[:4 + size]
                        if frame[12:14] == b"\x88\xb5":
                            frames.append(frame)
                            assert len(frames) <= COUNT, "unexpected extra frame"
                    log = serial.read_text(errors="replace") if serial.exists() else ""
                    assert "NET230 TX PROBE FAIL" not in log, log[-5000:]
                    if len(frames) == COUNT and "NET230 TX PROBE PASS" in log and chunk is None:
                        break
                assert serial.exists() and "NET230 TX PROBE PASS" in serial.read_text(errors="replace")
                assert len(frames) == COUNT, f"expected {COUNT} frames, captured {len(frames)}"
                for seq, frame in enumerate(frames):
                    assert frame == expected(seq), f"frame {seq}: wrong bytes, length or order"
                print(f"e1000 TX: PASS ({cpus} vCPU configured, {COUNT} exact frames, 12 full-ring recoveries)")
            except Exception:
                if serial.exists():
                    print(serial.read_text(errors="replace")[-6000:], file=sys.stderr)
                raise
            finally:
                if vm.poll() is None:
                    vm.terminate()
                    vm.wait(timeout=8)


if __name__ == "__main__":
    for cpus in (1, 4):
        run(Path(sys.argv[1]), cpus)
