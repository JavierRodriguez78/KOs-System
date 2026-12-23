#!/usr/bin/env python3
"""Actual guest HTTP requests to loopback-only peers, with a delayed GUI case."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode=True
from context_menu_test import wait
from ring3_tcp_test import Probe
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import run,glyph_text_origin

def trusted_iso(iso,root):
    tree=root/"tree";boot=tree/"boot";grub=boot/"grub";grub.mkdir(parents=True)
    subprocess.run(["xorriso","-osirrox","on","-indev",iso,
        "-extract","/boot/grub/grub.cfg",grub/"grub.cfg",
        "-extract","/boot/mykernel.bin",boot/"mykernel.bin",
        "-extract","/LICENSE-lwIP.txt",tree/"LICENSE-lwIP.txt"],
        check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    cfg=grub/"grub.cfg";lines=cfg.read_text().splitlines();count=0
    for i,line in enumerate(lines):
        if line.lstrip().startswith(("multiboot /boot/mykernel.bin ","multiboot2 /boot/mykernel.bin ")):
            if "entropy=" in line:raise RuntimeError("unexpected preauthorized seed")
            lines[i]+=" entropy=rdseed-vm";count+=1
    assert count>0
    cfg.chmod(cfg.stat().st_mode|0o200);cfg.write_text("\n".join(lines)+"\n")
    output=root/"http.iso"
    subprocess.run(["grub-mkrescue","-d","/usr/lib/grub/i386-pc","--output",output,tree],
                   check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    return output

def request(peer,method="GET"):
    peer.settimeout(12);buf=b""
    while b"\r\n\r\n" not in buf:
        part=peer.recv(128)
        if not part:raise RuntimeError("incomplete HTTP request")
        buf+=part
        if len(buf)>1536:raise RuntimeError("oversized request")
    assert buf.startswith(f"{method} /page?x=1 HTTP/1.1\r\n".encode()),buf
    assert b"Host: 10.0.2.100\r\n" in buf and b"fragment" not in buf
    assert b"Accept-Encoding: identity\r\n" in buf and b"Connection: close\r\n" in buf

HEAD=b"HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=UTF-8\r\n"
FIXED=HEAD+b"Content-Length: 4\r\n\r\npong"
CHUNK=HEAD+b"Transfer-Encoding: chunked\r\n\r\n2\r\npo\r\n2\r\nng\r\n0\r\n\r\n"
RESPONSES={"fixed":FIXED,"head":HEAD+b"Content-Length: 99\r\n\r\n",
           "chunked":CHUNK,"malformed":HEAD+b"Content-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\npong"}

def exchange(listener,started,finished,mode):
    if not started.wait(90):raise RuntimeError("guest did not launch")
    with listener.accept()[0] as peer:
        request(peer,"HEAD" if mode=="head" else "GET")
        if mode in ("timeout","cancel"):
            if not finished.wait(35): raise RuntimeError("client did not terminate")
            return
        response=RESPONSES[mode]
        # Split headers and payload at deterministic boundaries.
        for i in range(0,len(response),13):
            try:peer.sendall(response[i:i+13])
            except (BrokenPipeError,ConnectionResetError):
                if mode!="malformed":raise
                break
            time.sleep(.005)

class Scenario(Probe):
    def __init__(self,binary,listener,started,finished,result,cpu,mode):
        super().__init__([listener],result,started,cpu)
        self.binary=binary;self.listener=listener;self.mode=mode;self.finished=finished
    def prepare(self,disk,temp):
        super().prepare(disk,temp)
        root="::/home/users/0"
        for folder in ("::/home/users",root):
            if subprocess.run(["mdir","-i",disk,folder],capture_output=True).returncode:
                subprocess.run(["mmd","-i",disk,folder],check=True)
        subprocess.run(["mcopy","-o","-i",disk,self.binary,root+"/http.uelf"],check=True)
    def qemu_args(self,_temp):
        return ["-cpu","max,rdseed=on,hypervisor=on",
            "-netdev",f"user,id=http,restrict=on,guestfwd=tcp:10.0.2.100:80-tcp:127.0.0.1:{self.listener.getsockname()[1]}",
            "-device","e1000,netdev=http,mac=52:54:00:12:34:56"]
    def exercise(self,shot,qmp,type_text,key):
        command=f"run-tcp-web-user /home/users/0/http.uelf {self.mode}"
        if self.mode=="gui":
            tabs=ProgressTabs(shot,qmp,type_text,key);tabs.prepare_second()
            with self.listener.accept()[0] as peer:
                tabs.command(command);request(peer)
                start=time.monotonic()
                tabs.fresh_second_result()  # server withholds all response bytes
                peer.sendall(FIXED)
                elapsed=round((time.monotonic()-start)*1000)
                tabs.select(0)
                def complete():
                    frame=shot()
                    return (tabs._active_tab(frame)==(tabs.x,tabs.y) and
                            glyph_text_origin(frame,"UI wait PASS") is not None and
                            glyph_text_origin(frame,"finished with code 0") is not None)
                # The first column can be clipped by the window border.
                wait(complete,"HTTP response resumed and exited",12)
                print(f"HTTP GUI wait second tab: {elapsed} ms",flush=True)
            return
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            data=self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(data),80))
        type_text("ping -c 1 10.0.2.2");key("ret")
        wait(lambda:"probes, 1 replies" in screen(),"network ready",25)
        self.start.set()
        type_text(command);key("ret")
        try:
            wait(lambda:"HTTP PASS" in screen(),"HTTP probe",35)
            wait(lambda:"finished with code 0" in screen(),"clean probe exit",8)
        except RuntimeError as err:raise RuntimeError(screen()) from err
        finally:self.finished.set()

def main():
    if len(sys.argv)<4:raise SystemExit("usage: web_http_qemu_test.py ISO SEED UELF [mode...]")
    iso,disk,binary=[Path(x).resolve(strict=True) for x in sys.argv[1:4]]
    modes=sys.argv[4:] or ["fixed","head","chunked","malformed","timeout","cancel","gui"]
    with tempfile.TemporaryDirectory(prefix="kos-http-qemu-") as directory:
        root=Path(directory);trusted=trusted_iso(iso,root)
        cpus=[int(c) for c in os.environ.get("KOS_HTTP_TEST_CPUS","1,4").split(",")]
        if not cpus or any(c not in (1,4) for c in cpus):raise ValueError("test CPU counts must be 1 or 4")
        for cpu in cpus:
            os.environ["KOS_QEMU_CPUS"]=str(cpu)
            for mode in modes:
                with tempfile.TemporaryDirectory(dir=root,prefix=f"{mode}-{cpu}-") as d, socket.socket() as listener, ThreadPoolExecutor(max_workers=1) as pool:
                    started=threading.Event();finished=threading.Event()
                    listener.bind(("127.0.0.1",0));listener.listen(1);listener.settimeout(45)
                    result=None if mode=="gui" else pool.submit(exchange,listener,started,finished,mode)
                    try:
                        run(trusted,disk,mode=="gui",Path(d),scenario=Scenario(binary,listener,started,finished,result,cpu,mode))
                        if result:result.result(timeout=8)
                        print(f"Protected HTTP {mode} {cpu} vCPU: PASS",flush=True)
                    finally:started.set();finished.set()
if __name__=="__main__":main()
