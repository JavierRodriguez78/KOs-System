#!/usr/bin/env python3
"""Offline guest TLS validation. Fresh CA/keys only in a temporary lab."""
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
from pathlib import Path
import os
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
sys.dont_write_bytecode=True

from context_menu_test import wait
from ring3_tcp_test import Probe,recv_exact
from shell_scrollback_test import run
from web_tls_host_test import make_ca,make_server
from web_ca_test import leaf,intermediate
from web_ca_bundle import convert

def boot_iso(iso,root,seed,clock,reference):
    loc="/boot/grub/grub.cfg"
    tree=root/"tree";boot=tree/"boot";grub=boot/"grub"
    grub.mkdir(parents=True)
    subprocess.run(["xorriso","-osirrox","on","-indev",iso,
                    "-extract",loc,grub/"grub.cfg",
                    "-extract","/boot/mykernel.bin",boot/"mykernel.bin",
                    "-extract","/LICENSE-lwIP.txt",tree/"LICENSE-lwIP.txt"],
                    check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    cfg=grub/"grub.cfg"
    lines=cfg.read_text().splitlines();count=0
    for i,line in enumerate(lines):
        if line.lstrip().startswith(("multiboot /boot/mykernel.bin ",
                                      "multiboot2 /boot/mykernel.bin ")):
            if "entropy=" in line or "utc_reference=" in line:
                raise RuntimeError("Unexpected boot config")
            if seed:lines[i]+=" entropy=rdseed-vm"
            if clock:lines[i]+=f" utc_reference={reference}"
            count+=1
    assert count>0
    cfg.chmod(cfg.stat().st_mode | 0o200)
    cfg.write_text("\n".join(lines)+"\n")
    output=root/"tls.iso"
    subprocess.run(["grub-mkrescue","-d","/usr/lib/grub/i386-pc","--output",output,tree],
                   check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    return output

class Scenario(Probe):
    def __init__(self,binary,ca,listener,started,finished,result,cpu,mode,ref):
        super().__init__([listener] if listener else [],result,started,cpu)
        self.binary=binary;self.ca=ca;self.listener=listener;self.mode=mode
        self.finished=finished;self.ref=ref

    def prepare(self,disk,temp):
        super().prepare(disk,temp)
        root="::/home/users/0"
        for folder in ("::/home/users",root):
            if subprocess.run(["mdir","-i",disk,folder],capture_output=True).returncode:
                subprocess.run(["mmd","-i",disk,folder],check=True)
        for file,name in ((self.binary,"tls.uelf"),(self.ca,"tls.der")):
            subprocess.run(["mcopy","-o","-i",disk,file,root+"/"+name],check=True)

    def qemu_args(self,_temp):
        rtc=datetime.fromtimestamp(self.ref,timezone.utc).strftime("%Y-%m-%dT%H:%M:%S")
        args=["-cpu","max,rdseed=on,hypervisor=on","-rtc",f"base={rtc},clock=vm"]
        if self.listener:
            args+=["-netdev",f"user,id=tls,restrict=on,guestfwd=tcp:10.0.2.100:443-tcp:127.0.0.1:{self.listener.getsockname()[1]}",
                   "-device","e1000,netdev=tls,mac=52:54:00:12:34:56"]
        return args

    def exercise(self,shot,qmp,type_text,key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            data=self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(data),80))
        path="/home/users/0/tls.uelf"
        if self.listener:
            type_text("ping -c 1 10.0.2.2");key("ret")
            wait(lambda:"probes, 1 replies" in screen(),"network ready",25)
        self.start.set()
        launcher="run-tcp-web-user" if self.listener else "run-kcc-user"
        type_text(f"{launcher} {path} {self.mode}");key("ret")
        marker={"good":"TLS13 VERIFIED ECHO PASS","no-clock":"TLS NO CLOCK PASS",
                "ip":"TLS13 VERIFIED ECHO PASS","chain":"TLS13 VERIFIED ECHO PASS",
                "bundle":"TLS BUNDLE PASS","bundle-bad":"TLS BUNDLE PASS","no-seed":"TLS NO SEED PASS"}.get(self.mode,"TLS DENIED PASS")
        try:
            wait(lambda:marker in screen(),marker,45)
            wait(lambda:"finished with code 0" in screen(),"clean probe exit",15)
        except RuntimeError as err:
            raise RuntimeError(screen()) from err
        finally:
            self.finished.set()

def exchange(listener,started,finished,mode,key,crt):
    if not started.wait(90):raise RuntimeError("guest did not start")
    with listener.accept()[0] as raw:
        raw.settimeout(35)
        if mode=="timeout":
            if not finished.wait(35): raise RuntimeError("guest timeout did not return")
            return
        ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.minimum_version=ctx.maximum_version=ssl.TLSVersion.TLSv1_3
        ctx.load_cert_chain(crt,key)
        def sni(_sock,name,_ctx):
            if mode in ("good","chain","ip") and name!=(None if mode=="ip" else "tls.test"):raise ValueError("unexpected SNI")
        ctx.set_servername_callback(sni)
        try:
            with ctx.wrap_socket(raw,server_side=True) as conn:
                if mode not in ("good","chain","ip"):raise RuntimeError("unexpected verified handshake")
                assert recv_exact(conn,4)==b"ping"
                conn.sendall(b"pong")
                conn.unwrap().close()
        except (ssl.SSLError,ConnectionError,TimeoutError):
            if mode in ("good","chain","ip"):raise

def main():
    if len(sys.argv)<4:raise SystemExit("usage: web_tls_qemu_test.py <iso> <disk-seed> <uelf> [mode]")
    iso,disk,binary=[Path(x).resolve(strict=True) for x in sys.argv[1:4]]
    modes=[sys.argv[4]] if len(sys.argv)>=5 else ["no-seed","no-clock","good","wrong-ca","wrong-name","timeout","cancel"]
    if modes==["trust"]: modes=["chain","cn-only","ip","bad-ip","incomplete","bundle","bundle-bad"]
    with tempfile.TemporaryDirectory(prefix="kos-tls-qemu-") as d:
        root=Path(d);key,cert,ca=make_ca(root,"lab-ca");_,_,wrong=make_ca(root,"wrong-ca")
        sk,crt=make_server(root,key,cert)
        keys={}
        if any(m in modes for m in ("chain","cn-only","ip","bad-ip","incomplete")):
            keys["cn-only"]=leaf(root/"cn",key,cert,"tls.test",None)
            keys["ip"]=keys["bad-ip"]=leaf(root/"ip",key,cert,"ignored.test","IP:10.0.2.100")
            ik,ic=intermediate(root,key,cert)
            ck,cc=leaf(root/"chain",ik,ic,"tls.test","DNS:tls.test")
            full=root/"full.pem";full.write_bytes(cc.read_bytes()+ic.read_bytes())
            keys["chain"]=(ck,full);keys["incomplete"]=(ck,cc)
        candidate=root/"candidate.kca";damaged=root/"damaged.kca"
        if any(m.startswith("bundle") for m in modes):
            pem=Path(sys.argv[5]).resolve(strict=True)
            data=convert(pem.read_bytes())
            candidate.write_bytes(data);damaged.write_bytes(data+b"x")
        # The trusted guest UTC includes provisioning and RTC uncertainty.
        time.sleep(25)
        for cpu in (1,4):
            os.environ["KOS_QEMU_CPUS"]=str(cpu)
            for mode in modes:
                ref=int(time.time())
                with tempfile.TemporaryDirectory(dir=root,prefix=f"{mode}-{cpu}-") as tmp, ThreadPoolExecutor(max_workers=1) as pool:
                    temp=Path(tmp); started=threading.Event();finished=threading.Event()
                    trusted=boot_iso(iso,temp,mode!="no-seed",mode!="no-clock",ref)
                    listener=None;result=None
                    try:
                        if mode not in ("no-seed","no-clock","bundle","bundle-bad"):
                            listener=socket.socket();listener.bind(("127.0.0.1",0));listener.listen(1);listener.settimeout(45)
                            result=pool.submit(exchange,listener,started,finished,mode,*keys.get(mode,(sk,crt)))
                        run(trusted,disk,False,temp,scenario=Scenario(binary,{"wrong-ca":wrong,"bundle":candidate,"bundle-bad":damaged}.get(mode,ca),
                            listener,started,finished,result,cpu,mode,ref))
                        # QEMU guestfwd is a chardev; a cancelled guest stream
                        # may keep its host socket open until VM shutdown.
                        if result:result.result(timeout=8)
                        print(f"Protected TLS {mode} {cpu} vCPU: PASS",flush=True)
                    finally:
                        started.set();finished.set()
                        if listener:listener.close()
if __name__=="__main__":main()
