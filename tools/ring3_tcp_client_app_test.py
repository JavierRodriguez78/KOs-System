#!/usr/bin/env python3
"""Exercise two disk-loaded private TCP clients using separate Ring 3 grants."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
from threading import Event

from browser_runtime_test import build
from browser_entropy_test import authorized_iso
from account_test_helpers import create_account, switch_account
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from ring3_tcp_test import Probe, recv_exact
from shell_scrollback_test import run, glyph_text_origin


def exchange(listeners, start, done):
    if not start.wait(90):
        raise RuntimeError("guest did not launch TCP applications")
    with ExitStack() as stack:
        peers = [stack.enter_context(x.accept()[0]) for x in listeners]
        handles = []
        for i, peer in enumerate(peers):
            peer.settimeout(30)
            data = recv_exact(peer, 8)
            if data[4:] != bytes(range(1+i*16, 5+i*16)):
                raise RuntimeError("unexpected client marker")
            handles.append(data[:4])
        if handles[0] == handles[1] or bytes(4) in handles:
            raise RuntimeError("expected separate handles")
        for i, peer in enumerate(peers):
            peer.sendall(handles[1-i] + bytes(range(121+i*16, 125+i*16)))
        # Every guest first proves the read deadline expired before sending its payload.
        for i, peer in enumerate(peers):
            data = recv_exact(peer, 64)
            if data != bytes((13*k+i)&255 for k in range(64)):
                raise RuntimeError("incorrect client payload")
            peer.sendall(bytes(x ^ 0xa5 for x in data))
        for peer in peers:
            if recv_exact(peer, 1) != bytes([42]):
                raise RuntimeError("missing isolation/timeout acknowledgment")
        for peer in peers:
            peer.sendall(bytes([43]))
        # guestfwd is a QEMU chardev; a guest FIN need not close that
        # host connection immediately. Guest syscall results prove close/cancel.
        if not done.wait(90):
            raise RuntimeError("guest clients did not finish")


class Scenario(Probe):
    def __init__(self, binary, listeners, result, start, cpus, denial=False, done=None, web=False):
        super().__init__(listeners, result, start, cpus)
        self.binary = binary
        self.denial = denial
        self.done = done
        self.web = web
        self.launcher = "run-tcp-web-user" if web else "run-tcp-private-client"

    def qemu_args(self, temp):
        if not self.web:
            return super().qemu_args(temp)
        forwards = ",".join(
            f"guestfwd=tcp:10.0.2.100:{port}-tcp:127.0.0.1:{sock.getsockname()[1]}"
            for port, sock in zip((80,443), self.listeners)
        )
        return ["-cpu","max,rdseed=on,hypervisor=on",
                "-netdev",f"user,id=tcp,restrict=on,{forwards}",
                "-device","e1000,netdev=tcp,mac=52:54:00:12:34:56"]

    def prepare(self, disk, temp):
        super().prepare(disk, temp)
        root = "::/home/users/0"
        for folder in ("::/home/users", root):
            if subprocess.run(["mdir", "-i", str(disk), folder], capture_output=True).returncode:
                subprocess.run(["mmd", "-i", str(disk), folder], check=True)
        subprocess.run(["mcopy", "-i", str(disk), self.binary, root+"/cli.uelf"], check=True)

    def exercise(self, shot, qmp, type_text, key):
        path = "/home/users/0/cli.uelf"
        if self.denial:
            def screen():
                qmp("pmemsave", val=0xb8000, size=4000, filename=str(self.vga))
                data = self.vga.read_bytes()[::2]
                return "\n".join(data[i:i+80].decode("ascii", "replace").rstrip()
                                 for i in range(0,len(data),80))
            def command(line, marker):
                type_text(line)
                key("ret")
                try:
                    wait(lambda: marker in screen(), marker, 15)
                except RuntimeError as err:
                    raise RuntimeError(screen()) from err
            command("run-kcc-user "+path+" deny", "TCP NO GRANT PASS")
            wait(lambda: "finished with code 0" in screen(), "ungranted root exits cleanly", 15)
            print("Private TCP client denial: PASS (ungranted root)", flush=True)
            create_account(lambda line: (type_text(line), key("ret")), screen, 'netguest', 'labpass')
            switch_account(lambda line:(type_text(line),key("ret")),screen,"netguest","labpass")
            command(self.launcher+" "+path+" a", "root foreground protected shell required")
            return
        tabs = ProgressTabs(shot,qmp,type_text,key)
        tabs.prepare_second()
        def visible(marker, timeout=30):
            try:
                return wait(lambda: glyph_text_origin(shot(), marker) is not None, marker, timeout)
            except RuntimeError:
                debug = os.environ.get("KOS_PRIVATE_CLIENT_TEST_SCREEN")
                if debug:
                    qmp("screendump", filename=debug)
                if self.exchange_result.done():
                    self.exchange_result.result()
                raise

        def prompt_after(marker):
            # After a foreground command, require a prompt below its result;
            # the previous prompt can remain visible while the app is running.
            def ready():
                frame = shot()
                pos = glyph_text_origin(frame, marker)
                if pos is None:
                    return False
                width, height, rgb = frame
                cropped_y = pos[1] + 16
                if cropped_y >= height:
                    return False
                return glyph_text_origin((width, height - cropped_y, rgb[cropped_y * width * 3:]), "@kos:") is not None
            wait(ready, "new prompt after " + marker, 10)
            time.sleep(0.3)

        def clear_wait(marker):
            tabs.command("clear")
            time.sleep(0.5)
            def ready():
                frame = shot()
                prompt = glyph_text_origin(frame, "@kos:")
                return (prompt is not None and prompt[1] <= tabs.y + 20
                        and not glyph_text_origin(frame, marker)
                        and not glyph_text_origin(frame, "finished with code"))
            wait(ready, "fresh terminal prompt after clear", 10)
            time.sleep(0.3)

        tabs.select(0, prompt=True)
        # Match the suffix as the graphical terminal can clip the first
        # pixel column of text (the text-mode denial above checks the full line).
        clear_wait("NO GRANT PASS")
        tabs.command("run-kcc-user " + path + " deny")
        visible("NO GRANT PASS")
        visible("finished with code 0")
        prompt_after("finished with code 0")
        clear_wait("NO GRANT PASS")
        tabs.command("ping -c 1 10.0.2.2")
        visible("probes, 1 replies", 20)
        prompt_after("probes, 1 replies")
        clear_wait("probes, 1 replies")
        self.start.set()
        tabs.command(self.launcher+" " + path + " a")
        visible("CLIENT READY")
        tabs.select(1, prompt=True)
        clear_wait("CLIENT PASS")
        tabs.command(self.launcher+" " + path + " b")
        visible("CLIENT PASS", 40)
        visible("finished with code 0")
        tabs.select(0)
        visible("CLIENT PASS", 40)
        visible("finished with code 0")
        self.done.set()
        self.exchange_result.result(timeout=3)


if __name__ == "__main__":
    web = len(sys.argv)==4 and sys.argv[3]=="--web"
    if len(sys.argv)!=3 and not web:
        raise SystemExit("usage: ring3_tcp_client_app_test.py <iso> <seed> [--web]")
    iso, seed = [Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    with tempfile.TemporaryDirectory(prefix="kos-client-build-") as builddir:
        binary = Path(builddir)/"cli.uelf"
        build(binary,"tcp_web_client_probe.c" if web else "tcp_private_client_probe.c")
        test_iso=authorized_iso(iso,Path(builddir)) if web else iso
        os.environ["KOS_QEMU_CPUS"]="1"
        with tempfile.TemporaryDirectory(prefix="kos-client-denial-") as directory:
            # No forwarded host port is needed to prove missing grants.
            with socket.socket() as listener:
                listener.bind(("127.0.0.1",0)); listener.listen(1)
                run(iso,seed,False,Path(directory),scenario=Scenario(binary,[listener],None,None,1,True,web=web))
        for cpu in (1,4):
            os.environ["KOS_QEMU_CPUS"]=str(cpu)
            with ExitStack() as stack:
                temp = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="kos-client-app-")))
                listeners=[stack.enter_context(socket.socket()) for _ in range(2)]
                for listener in listeners:
                    listener.bind(("127.0.0.1",0)); listener.listen(1); listener.settimeout(50)
                pool=stack.enter_context(ThreadPoolExecutor(max_workers=1))
                start=Event(); done=Event()
                stack.callback(start.set); stack.callback(done.set)
                result=pool.submit(exchange,listeners,start,done)
                run(test_iso,seed,True,temp,scenario=Scenario(binary,listeners,result,start,cpu,done=done,web=web))
                result.result(timeout=2)
            print(f"{'Web' if web else 'Private'} TCP application clients: PASS ({cpu} vCPU, two processes, timeout, isolation, close/cancel)",flush=True)
