#!/usr/bin/env python3
"""Verify a real Ring 3 owner listening on the private QEMU link."""
import os
import re
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

from account_test_helpers import create_account
from context_menu_test import wait
from shell_scrollback_test import run
from tcp_server_ipv4_test import read_exact


TRANSFER_BLOCK_BYTES = 512
TRANSFER_ROUNDS = 16
TRANSFER_BUDGET_S = 10


def sustained_echo(peer):
    start = time.monotonic()
    stop = start + TRANSFER_BUDGET_S

    def limit():
        remaining = stop - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("Ring 3 e1000 sustained transfer exceeded 10 seconds")
        peer.settimeout(remaining)

    def recv_block(expected_length):
        data = bytearray()
        while len(data) < expected_length:
            limit()
            part = peer.recv(expected_length - len(data))
            if not part:
                raise RuntimeError("Ring 3 accepted socket closed during sustained transfer")
            data.extend(part)
        return data

    for round_index in range(TRANSFER_ROUNDS):
        data = bytes((round_index * 19 + pos * 13 + (pos >> 8)) & 255
                     for pos in range(TRANSFER_BLOCK_BYTES))
        limit()
        peer.sendall(data)
        expected = bytes(value ^ 0xA5 for value in data)
        if recv_block(len(expected)) != expected:
            raise RuntimeError(f"Incorrect Ring 3 e1000 payload at round {round_index}")
    elapsed = time.monotonic() - start
    if elapsed > TRANSFER_BUDGET_S:
        raise TimeoutError(f"Ring 3 e1000 sustained transfer took {elapsed:.2f} seconds")
    return elapsed


def read_ring_counters(visible):
    tx = re.search(r"^TX queued=\d+ complete=(\d+)", visible, re.M)
    rx = re.search(r"^RX delivered=\d+ descriptors=(\d+)", visible, re.M)
    reset = re.search(r"^Recovery watchdog=\d+ reset=(\d+) failed=\d+$", visible, re.M)
    if not (tx and rx and reset):
        return None
    return tuple(int(match[1]) for match in (tx, rx, reset))


def ring_usage(before, after, capacities):
    tx, rx = (after[i] - before[i] for i in range(2))
    if after[2] != before[2]:
        raise RuntimeError(f"e1000 reset during Ring 3 matrix: before={before} after={after}")
    if tx < 2 * capacities[0] or rx < 2 * capacities[1]:
        raise RuntimeError(f"Expected two e1000 ring turns per direction, got TX={tx}, RX={rx}; "
                           f"ring capacities={capacities}")
    return tx, rx


def ring_capacities():
    header = (Path(__file__).resolve().parents[1] /
              "kernel/include/drivers/net/e1000/e1000_consts.hpp")
    constants = header.read_text(encoding="utf-8")
    return tuple(int(re.search(rf"\b{direction}_DESC_COUNT\s*=\s*(\d+)\s*;", constants)[1])
                 for direction in ("TX", "RX"))


def check_ring3_memory(output):
    rows = re.findall(r"NET237 RING3 MEMORY ([a-z-]+) baseline=(\d+) used=(\d+) peak=(\d+) cap=(\d+)", output)
    names = {"heap-bytes", "tcp-pcb", "tcp-seg", "pbuf-pool", "pbuf-header", "tcp-listen"}
    if len(rows) != len(names) or {row[0] for row in rows} != names:
        raise RuntimeError(f"Incomplete Ring 3 memory metrics: {rows}")
    active = {"heap-bytes", "tcp-pcb", "tcp-seg", "tcp-listen"}
    for name, baseline, used, peak, cap in rows:
        baseline, used, peak, cap = map(int, (baseline, used, peak, cap))
        if not (baseline == used <= peak <= cap) or (name in active and peak == baseline):
            raise RuntimeError(f"Ring 3 memory out of bounds: {name} {baseline}/{used}/{peak}/{cap}")
        print(f"Ring 3 memory {name}: baseline {baseline}, final {used}, peak {peak}/{cap}", flush=True)
    fixed = re.search(r"NET237 RING3 MEMORY fixed mailbox=(\d+) streams=(\d+) queue=(\d+)", output)
    if not fixed or not all(int(n) > 0 for n in fixed.groups()):
        raise RuntimeError("Missing fixed TCP storage sizes")
    if "NET237 RING3 MEMORY cleanup slots=0 worker_clear=1" not in output:
        raise RuntimeError("Ring 3 TCP worker or mailbox slots remain live")
    print(f"Ring 3 fixed TCP storage: mailbox {fixed[1]}, streams {fixed[2]}, queue {fixed[3]} bytes", flush=True)


class Probe:
    def __init__(self, cpus, ss, loopback, pair=False, memory=False):
        self.ss = ss
        self.loopback = loopback
        self.pair = pair
        self.memory = memory
        if loopback:
            return
        self.address = "10.0.2.77" if cpus == 1 else "10.0.2.15"
        self.static = cpus == 1
        with socket.socket() as reservation:
            reservation.bind(("127.0.0.1", 0))
            self.port = reservation.getsockname()[1]

    def prepare(self, disk, temp):
        self.temp = temp
        if self.loopback:
            return
        config = temp / "network.cfg"
        mode = (f"mode=static\nip={self.address}\nmask=255.255.255.0\n"
                "gateway=10.0.2.2\ndns=10.0.2.2\n") if self.static else "mode=dhcp\n"
        config.write_text("ifname=eth0\n" + mode, encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config),
                        "::/etc/network.cfg"], check=True)

    def qemu_args(self, _temp):
        if self.loopback:
            return []  # The shared runner supplies -nic none.
        forward = f"hostfwd=tcp:127.0.0.1:{self.port}-{self.address}:19010"
        return ["-netdev", f"user,id=passive,restrict=on,{forward}",
                "-device", "e1000,netdev=passive,mac=52:54:00:12:34:56"]

    def exercise(self, _shot, qmp, type_text, key):
        vga = self.temp / "passive.bin"

        def screen():
            qmp("pmemsave", val=0xB8000, size=4000, filename=str(vga))
            data = vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line):
            type_text(line)
            key("ret")

        def completed(marker):
            visible = screen()
            if "runuser: exit " in visible and "runuser: exit 0" not in visible:
                raise RuntimeError(visible)
            return marker in visible and "runuser: exit 0" in visible

        if self.pair:
            command("runuser tcp-ungranted")
            wait(lambda: completed("TCP capability denial PASS"), "client capability denial", 10)
            command("clear")
            wait(lambda: "runuser: exit " not in screen(), "clear last result", 5)
            command("runuser probe-tcp-passive-denied")
            wait(lambda: completed("TCP passive capability denial PASS"), "listener capability denial", 10)
            for suffix in ("", " cancel", ""):
                command("clear")
                wait(lambda: "capability denial" not in screen() and "TCP pair PASS" not in screen(),
                     "clear prior checkpoint", 5)
                start = time.monotonic()
                command("runuser probe-tcp-local-pair" + suffix)

                def pair_complete():
                    visible = screen()
                    if "TCP pair FAIL" in visible:
                        raise RuntimeError(visible)
                    return all(x in visible for x in ("TCP local server 8192 each way PASS",
                               "TCP local client 8192 each way PASS", "TCP local server PASS",
                               "TCP local client PASS", "Ring 3 TCP pair PASS"))

                wait(pair_complete, "both protected processes, exact payload and cleanup", 20)
                print(f"Ring 3 local pair: 8192 bytes each way, "
                      f"{'cancel' if suffix else 'FIN'}, {time.monotonic() - start:.3f}s",
                      flush=True)
            if self.memory:
                command("runuser probe-tcp-memory-report")
                serial = self.temp / "serial.log"
                def memory_complete():
                    output = serial.read_text(errors="replace")
                    if "NET237 RING3 MEMORY FAIL" in output:
                        raise RuntimeError(output[-4000:])
                    return output if "NET237 RING3 MEMORY PASS" in output else None
                check_ring3_memory(wait(memory_complete, "natural TCP resource release", 155))
            return

        if self.ss:
            create_account(command, screen, 'netalpha', 'labpass')
            wait(lambda: "User added" in screen(), "unprivileged fixture owner", 10)
        command("runuser probe-tcp-passive-denied")
        wait(lambda: completed("TCP passive capability denial PASS"), "capability denial", 10)
        serial = self.temp / "serial.log"

        def netstats():
            command("clear")
            wait(lambda: "Recovery watchdog=" not in screen() and "root@kos:" in screen(),
                 "clear before reading driver counters", 5)
            command("netstats")

            def finished():
                visible = screen()
                if "netstats: e1000 inactive" in visible:
                    raise RuntimeError(visible)
                rows = visible.rstrip().splitlines()
                return read_ring_counters(visible) if rows and rows[-1].endswith("#") else None

            return wait(finished, "fresh e1000 counters", 6)

        before = netstats() if not self.loopback else None

        def cancel_and_rebind():
            command("clear")
            wait(lambda: "runuser: exit " not in screen(), "clear last result", 5)
            command("runuser probe-tcp-passive-cancel")
            wait(lambda: completed("TCP passive cancel and rebind PASS"),
                 "accept deadline, cancellation and rebind", 12)
            events = serial.read_text(errors="replace").count("NET234 RING3 ACCEPT READY")
            if events != 4:
                raise RuntimeError(f"Expected two paired and two unpaired accepts, got {events} total")
            if self.ss:
                command("ss -t")
                wait(lambda: "ss: no visible TCP sockets." in screen(),
                     "cancelled and closed listeners no longer visible", 10)

        for attempt in range(1, 3 if self.loopback else 4):
            orderly_close = attempt == 3
            if orderly_close:
                # A normally closed TCP connection may keep the port in TIME_WAIT.
                # Exercise immediate rebind after cancellation, not after a FIN.
                cancel_and_rebind()
            command("clear")
            wait(lambda: "runuser: exit " not in screen(), "clear last result", 5)
            probe = "probe-tcp-passive-close" if orderly_close else "probe-tcp-passive"
            command(f"runuser {probe}")
            def ready():
                visible = screen()
                if "runuser: exit " in visible or "runuser: timeout" in visible:
                    raise RuntimeError(visible)
                expected = attempt + (2 if orderly_close else 0)
                return serial.read_text(errors="replace").count("NET234 RING3 ACCEPT READY") == expected

            if self.loopback:
                def loopback_done():
                    output = serial.read_text(errors="replace")
                    if "NET234 LOOPBACK FAIL" in output:
                        raise RuntimeError(output[-4000:])
                    user_done = completed("TCP Ring 3 passive PASS")
                    return (output.count("NET234 LOOPBACK EXCHANGE AND RELEASE PASS") == attempt
                            and user_done)
                wait(loopback_done, f"guest-only echo and release {attempt}", 12)
                continue
            wait(ready, f"Ring 3 accept {attempt}", 10)
            with socket.create_connection(("127.0.0.1", self.port), timeout=5) as peer:
                peer.sendall(b"Q")
                if read_exact(peer, 1) != b"R":
                    raise RuntimeError("Incorrect reply on accepted Ring 3 socket")
                elapsed = sustained_echo(peer)
                print(f"Ring 3 e1000 sustained: {TRANSFER_BLOCK_BYTES * TRANSFER_ROUNDS} bytes each way, "
                      f"owner {attempt}, {elapsed:.3f}s (limit {TRANSFER_BUDGET_S}s)", flush=True)
                peer.settimeout(5)
                peer.sendall(b"S")
                marker = "TCP passive listener independence PASS" if orderly_close else "TCP Ring 3 passive PASS"
                wait(lambda: completed(marker), "owner exit", 10)
                if self.ss:
                    output = screen().splitlines()
                    listeners = [line for line in output if line.startswith("LISTEN ")]
                    if listeners != [f"LISTEN {self.address}:19010 *:* 0 0"]:
                        raise RuntimeError(f"Wrong ss listener: {listeners!r}")
                    rows = [line for line in output if line.startswith("ESTAB ")]
                    if (len(rows) != 1 or f"{self.address}:19010 " not in rows[0] or
                            "10.0.2.2:" not in rows[0]):
                        raise RuntimeError(f"Wrong incoming ss rows: {rows!r}")
                try:
                    if peer.recv(1):
                        raise RuntimeError("Accepted stream survived owner exit")
                except ConnectionResetError:
                    if orderly_close:
                        raise RuntimeError("Explicit close reset the peer instead of delivering TCP EOF")
            if self.ss:
                command("ss -t")
                wait(lambda: "ss: no visible TCP sockets." in screen(),
                     "reaped socket no longer visible to root", 10)

        if before is not None:
            after = netstats()
            capacities = ring_capacities()
            tx, rx = ring_usage(before, after, capacities)
            print(f"Ring 3 e1000 descriptors: TX reclaimed +{tx} (ring {capacities[0]}), "
                  f"RX processed +{rx} (ring {capacities[1]}), no resets", flush=True)



if __name__ == "__main__":
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] not in ("--ss", "--loopback", "--pair", "--pair-memory")):
        raise SystemExit("usage: ring3_tcp_passive_test.py <iso> <seed> [--ss | --loopback | --pair | --pair-memory]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    mode = sys.argv[3] if len(sys.argv) == 4 else ""
    ss = mode == "--ss"
    memory = mode == "--pair-memory"
    pair = memory or mode == "--pair"
    loopback = pair or mode == "--loopback"
    for cpus in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpus)
        with tempfile.TemporaryDirectory(prefix="kos-ring3-passive-") as work:
            run(iso, seed, False, Path(work), scenario=Probe(cpus, ss, loopback, pair, memory))
        if pair:
            print(f"TCP Ring 3 local pair: PASS ({cpus} vCPU, no NIC, both owners isolated, port reused)",
                  flush=True)
            continue
        if loopback:
            print(f"TCP Ring 3 guest-only loopback: PASS ({cpus} vCPU, no NIC, two echoes and rebind)", flush=True)
            continue
        print(f"TCP Ring 3 passive: PASS ({cpus} vCPU, capability denial, three owners, "
              "accept copyout retry, data, exit, listener independence, orderly EOF, timeout, cancellation and rebind)", flush=True)
        if ss:
            print(f"TCP incoming ss: PASS ({cpus} vCPU, reserved child hidden, "
                  "correct listener and stream for the unprivileged owner, no stale rows)", flush=True)
