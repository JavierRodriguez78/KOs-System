#!/usr/bin/env python3
"""Exercise real disk-loaded Ring 3 ELF apps using explicit local TCP grants."""
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time

from browser_runtime_test import build
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import run, glyph_text_origin


class Scenario:
    def __init__(self, binary, nic=False, text_denial=False):
        self.binary = binary
        self.nic = nic
        self.text_denial = text_denial

    def prepare(self, disk, temp):
        root = "::/home/users/0"
        for folder in ("::/home/users", root):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)
        subprocess.run(["mcopy", "-i", str(disk), self.binary, root + "/loc.uelf"], check=True)
        self.capture = temp / "local.pcap"
        self.vga = temp / "local-vga.bin"
        if self.nic:
            config = temp / "network.cfg"
            config.write_text("ifname=eth0\nmode=static\nip=10.0.2.77\nmask=255.255.255.0\n"
                              "gateway=10.0.2.2\ndns=10.0.2.2\n", encoding="ascii")
            subprocess.run(["mcopy", "-o", "-i", str(disk), config, "::/etc/network.cfg"], check=True)

    def qemu_args(self, _temp):
        if not self.nic:
            return []
        return ["-netdev", "user,id=local,restrict=on", "-device", "e1000,netdev=local",
                "-object", f"filter-dump,id=cap,netdev=local,file={self.capture}"]

    def exercise(self, shot, qmp, type_text, key):
        if self.text_denial:
            def screen():
                qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
                data = self.vga.read_bytes()[::2]
                return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                                 for i in range(0, len(data), 80))
            def command(line):
                type_text(line)
                key("ret")
            command("run-kcc-user /home/users/0/loc.uelf deny")
            wait(lambda: "TCP NO GRANT PASS" in screen() and "finished with code 0" in screen(),
                 "ordinary root application has no TCP capability", 15)
            create_account(command, screen, 'netguest', 'labpass')
            wait(lambda: "User added" in screen(), "create disposable user", 10)
            switch_account(command,screen,"netguest","labpass")
            wait(lambda: "netguest@kos:" in screen(), "standard user prompt", 10)
            command("run-tcp-local-server /home/users/0/loc.uelf server")
            wait(lambda: "root foreground protected shell required" in screen(), "non-root grant denied", 15)
            print("Local TCP denial: PASS (ungranted root and standard user)", flush=True)
            return
        tabs = ProgressTabs(shot, qmp, type_text, key)
        tabs.prepare_second()
        def visible(text, timeout=15):
            try:
                return wait(lambda: glyph_text_origin(shot(), text) is not None, text, timeout)
            except RuntimeError:
                debug = os.environ.get("KOS_LOCAL_TEST_SCREEN")
                if debug:
                    qmp("screendump", filename=debug)
                raise
        def clear_wait(marker):
            tabs.command("clear")
            # Key delivery and the shell's clear handler are asynchronous.
            time.sleep(0.5)
            def ready():
                frame = shot()
                prompt = glyph_text_origin(frame, "@kos:")
                return (prompt is not None and prompt[1] <= tabs.y + 20 and
                        not glyph_text_origin(frame, marker))
            wait(ready, "fresh terminal prompt after clear", 8)
            time.sleep(0.3)
        path = "/home/users/0/loc.uelf"
        tabs.command("run-kcc-user " + path + " deny")
        visible("NO GRANT PASS")
        visible("finished with code 0")
        clear_wait("NO GRANT PASS")
        for repeat in range(2):
            tabs.select(0, prompt=True)
            clear_wait("SERVER PASS")
            tabs.command("run-tcp-local-server " + path + " server")
            visible("SERVER READY")
            tabs.select(1, prompt=True)
            clear_wait("CLIENT PASS")
            tabs.command("run-tcp-local-client " + path + " client")
            visible("CLIENT PASS", 20)
            visible("finished with code 0")
            tabs.select(0)
            visible("SERVER PASS", 20)
            visible("finished with code 0")
            print(f"Application localhost pair {repeat + 1}: PASS", flush=True)
        if self.nic:
            tabs.select(1, prompt=True)
            clear_wait("CLIENT PASS")
            tabs.command("ping -c 1 10.0.2.2")
            visible("probes, 1 replies", 15)


    def check_capture(self):
        if not self.nic:
            return
        data = self.capture.read_bytes()
        if len(data) < 24 or data[:4] not in (b"\xd4\xc3\xb2\xa1", b"\xa1\xb2\xc3\xd4"):
            raise RuntimeError("Missing or unknown e1000 packet capture")
        endian = "<" if data[0] == 0xd4 else ">"
        pos = 24
        saw_icmp = False
        while pos < len(data):
            if pos + 16 > len(data):
                raise RuntimeError("Truncated capture record")
            _, _, size, _ = struct.unpack_from(endian + "IIII", data, pos)
            pos += 16
            packet = data[pos:pos+size]
            if len(packet) != size:
                raise RuntimeError("Truncated capture frame")
            if len(packet) >= 34 and packet[12:14] == b"\x08\x00":
                if packet[23] == 6:
                    raise RuntimeError("TCP frame escaped to the e1000 NIC")
                if packet[23] == 1:
                    saw_icmp = True
            pos += size
        if not saw_icmp:
            raise RuntimeError("The capture does not prove a functioning e1000 link")
        print("Physical TCP output: zero TCP frames; positive ICMP control on private e1000", flush=True)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("usage: ring3_tcp_local_app_test.py <iso> <seed>")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-local-app-") as work:
        binary = Path(work) / "loc.uelf"
        build(binary, "tcp_local_probe.c")
        os.environ["KOS_QEMU_CPUS"] = "1"
        with tempfile.TemporaryDirectory(prefix="kos-local-denial-") as vm:
            run(iso, seed, False, Path(vm), scenario=Scenario(binary, text_denial=True))
        for cpu in (1, 4):
            os.environ["KOS_QEMU_CPUS"] = str(cpu)
            with tempfile.TemporaryDirectory(prefix="kos-local-app-vm-") as vm:
                scenario = Scenario(binary, nic=cpu == 4)
                run(iso, seed, True, Path(vm), scenario=scenario)
                scenario.check_capture()
            print(f"Real application TCP: PASS ({cpu} vCPU, root grant, isolation, two exchanges)", flush=True)
