#!/usr/bin/env python3
"""Authorized TCP listening in the normal image (#615), in QEMU.

Boots the normal image (with the entropy that TCP needs authorized) on an
isolated e1000 link: QEMU user networking with restrict=on, so the guest
reaches nothing outside, and one host forward to the guest's port 8080.
Real clients on the host connect through that forward. In the text console:

  - before anything runs, nothing listens: a host client gets no answer;
  - an ungranted process cannot listen or accept (runuser tcp-abi-disabled);
  - webserver selftest: the loopback checks (busy port, refused address,
    two exchanges with end of stream, a queued accept revoked, a rebind);
  - webserver listen lan 8080 2: two host clients connected at the same
    time, each answered, then the listener closes and nothing listens;
  - Ctrl+C while a client is connected: the process stops, its connection
    and listener go, and a new listener takes the same port at once;
  - a standard user: LAN, every interface and port 80 refused, loopback
    allowed (its own selftest passes).

Usage: webserver_listen_qemu_test.py ISO SEED   (KOS_QEMU_CPUS: 1 and 4 by default)
"""
from pathlib import Path
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
sys.dont_write_bytecode = True
from browser_entropy_test import authorized_iso
from shell_scrollback_test import run
from context_menu_test import wait
from account_test_helpers import create_account, switch_account


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Client:
    """One host connection through the forward; reads until the guest closes."""

    def __init__(self, port):
        self.sock = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.data = b""
        self.closed = False

    def send(self, data):
        self.sock.sendall(data)

    def read_all(self, timeout=20):
        self.sock.settimeout(timeout)
        try:
            while True:
                chunk = self.sock.recv(512)
                if not chunk:
                    self.closed = True
                    break
                self.data += chunk
        except (ConnectionResetError, socket.timeout):
            pass
        return self.data

    def close(self):
        self.sock.close()


def nothing_answers(port, wait_s=4.0):
    """A host client through the forward gets no bytes back: no listener."""
    try:
        c = Client(port)
    except OSError:
        return True
    try:
        c.send(b"anyone?\n")
        return c.read_all(wait_s) == b""
    except OSError:
        return True
    finally:
        c.close()


class Scenario:
    def __init__(self):
        self.host_port = free_port()
        self.results = []

    def prepare(self, disk, temp):
        self.vga = temp / "webserver-vga.bin"
        config = temp / "network.cfg"
        config.write_text("ifname=eth0\nmode=static\nip=10.0.2.15\nmask=255.255.255.0\n"
                          "gateway=10.0.2.2\ndns=10.0.2.3\n", encoding="ascii")
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(config), "::/etc/network.cfg"], check=True)
        binary = temp / "webserver.uelf"
        subprocess.run(["mcopy", "-i", str(disk), "::/BIN/webserver.uelf", str(binary)], check=True)
        assert binary.read_bytes()[:7] == b"\x7fELF\x01\x01\x01", "missing protected ELF32 webserver"

    def qemu_args(self, _temp):
        return ["-cpu", "max,rdseed=on,hypervisor=on",
                "-netdev", f"user,id=lab,restrict=on,hostfwd=tcp:127.0.0.1:{self.host_port}-:8080",
                "-device", "e1000,netdev=lab"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i + 80].decode("ascii", "replace").rstrip()
                             for i in range(0, len(data), 80))

        def command(line):
            type_text(line)
            key("ret")

        def prompt_ready():
            rows = [r for r in screen().splitlines() if r.strip()]
            return bool(rows) and rows[-1].rstrip().endswith(("#", "$"))

        def fresh():
            command("clear")
            wait(lambda: len([r for r in screen().splitlines() if r.strip()]) == 1 and prompt_ready(),
                 "cleared prompt", 20)

        def expect(check, description, budget=30):
            try:
                wait(check, description, budget)
            except RuntimeError:
                print("VGA:\n" + screen(), flush=True)
                raise

        def run_and_expect(line, marker, budget=40):
            fresh()
            command(line)
            expect(lambda: marker in screen(), marker, budget)
            expect(prompt_ready, "prompt after " + line)

        # Nothing listens at boot: the forward reaches no listener
        assert nothing_answers(self.host_port), "a listener answered before any start"
        self.results.append("no listener at boot")
        run_and_expect("runuser tcp-abi-disabled", "TCP connect disabled PASS")
        self.results.append("ungranted process cannot listen")
        run_and_expect("webserver selftest", "webserver selftest: PASS", 60)
        assert "FAIL" not in screen(), screen()
        self.results.append("loopback selftest")

        # Two host clients at the same time through the isolated e1000 link
        fresh()
        command("webserver listen lan 8080 2")
        expect(lambda: "listening on 10.0.2.15:8080 (lan)" in screen(), "LAN listener")
        assert "reachable from the local network" in screen(), "missing scope warning"
        clients = [Client(self.host_port), Client(self.host_port)]
        time.sleep(1.0)
        clients[1].send(b"second client\r\n")
        clients[0].send(b"first client\n")
        replies = [None, None]
        threads = [threading.Thread(target=lambda i=i: replies.__setitem__(i, clients[i].read_all()))
                   for i in range(2)]
        for t in threads: t.start()
        for t in threads: t.join(30)
        for c in clients: c.close()
        texts = sorted(r.decode("ascii", "replace") for r in replies if r)
        assert len(texts) == 2, replies
        assert any(t.startswith("KOS-WS ") and t.endswith(" first client\n") for t in texts), texts
        assert any(t.startswith("KOS-WS ") and t.endswith(" second client\n") for t in texts), texts
        assert {t.split()[1] for t in texts} == {"1", "2"}, texts
        assert all(c.closed for c in clients), "the guest did not close each connection (FIN)"
        expect(lambda: "stopped, listener closed (2 answered)" in screen(), "listener closed", 20)
        expect(prompt_ready, "prompt after listen", 20)
        assert nothing_answers(self.host_port), "the port still answers after the listener closed"
        self.results.append("two concurrent LAN clients, FIN, release")

        # Ctrl+C with a client connected: everything goes, the port is free again
        fresh()
        command("webserver listen lan 8080 2")
        expect(lambda: "listening on 10.0.2.15:8080 (lan)" in screen(), "LAN listener again", 30)
        held = Client(self.host_port)
        expect(lambda: "connection 1 accepted" in screen(), "held connection accepted", 20)
        key("ctrl", "c")
        expect(prompt_ready, "prompt after Ctrl+C", 20)
        data = held.read_all(10)
        assert not data.startswith(b"KOS-WS"), data
        held.close()
        fresh()
        command("webserver listen lan 8080 1")
        expect(lambda: "listening on 10.0.2.15:8080 (lan)" in screen(), "rebind after Ctrl+C", 30)
        after = Client(self.host_port)
        after.send(b"after cancel\n")
        reply = after.read_all()
        after.close()
        assert reply == b"KOS-WS 1 after cancel\n", reply
        expect(lambda: "stopped, listener closed (1 answered)" in screen(), "single answer", 20)
        expect(prompt_ready, "prompt after single answer", 20)
        self.results.append("Ctrl+C releases connection and port")

        # A standard user: loopback only, no privileged port
        def vga():
            return screen()
        create_account(command, vga, "webguest", "labpass")
        switch_account(command, vga, "webguest", "labpass")
        run_and_expect("webserver listen lan 8080 1", "not allowed")
        run_and_expect("webserver listen all 8080 1", "not allowed")
        run_and_expect("webserver listen 80 1", "not allowed")
        run_and_expect("webserver selftest 8090", "webserver selftest: PASS", 60)
        assert nothing_answers(self.host_port), "a refused user opened the LAN port"
        self.results.append("standard user: loopback only")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit(__doc__.strip().splitlines()[-1])
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    cpus = [c for c in os.environ.get("KOS_QEMU_CPUS", "1,4").split(",") if c]
    with tempfile.TemporaryDirectory(prefix="webserver-listen-") as root:
        trusted = authorized_iso(iso, Path(root))
        for cpu in cpus:
            os.environ["KOS_QEMU_CPUS"] = cpu
            scenario = Scenario()
            with tempfile.TemporaryDirectory(prefix="webserver-vm-") as vm:
                run(trusted, seed, False, Path(vm), scenario=scenario)
            print(f"webserver listener: PASS ({cpu} vCPU: " + "; ".join(scenario.results) + ")", flush=True)
