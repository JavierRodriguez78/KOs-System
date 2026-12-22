#!/usr/bin/env python3
"""DNS-to-TCP application test on a private static e1000 socket network."""
from pathlib import Path
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
from threading import Event

from browser_entropy_test import authorized_iso
from browser_runtime_test import build
from context_menu_test import wait
from ring3_trace_fixture import trace_fixture, checksum, ROUTER_IP, ROUTER_MAC
from shell_scrollback_test import run

APP = "/home/users/0/n.uelf"
TCP_IP = socket.inet_aton("10.0.2.100")
LOCAL = socket.inet_aton("10.0.2.77")
QUESTION = b"\x03tcp\x04test\x00\x00\x01\x00\x01"
ROUTE = b"\x05route\x04test\x00\x00\x01\x00\x01"
MISSING = b"\x07missing\x04test\x00\x00\x01\x00\x01"
MASK = 0xffffffff


def ipv4(mac, src, dst, proto, payload):
    h = struct.pack("!BBHHHBBH4s4s", 0x45, 0, len(payload)+20, 1, 0, 64, proto, 0, src, dst)
    h = h[:10]+struct.pack("!H",checksum(h))+h[12:]
    return (mac+ROUTER_MAC+b"\x08\x00"+h+payload).ljust(60,b"\x00")


class Peer:
    """A bounded deterministic two-flow reference, not a general TCP server."""
    def __init__(self):
        self.queries = []
        self.flows = {}
        self.arp = 0
        self.tcp_frames = []

    def tcp_reply(self, mac, port, client_port, seq, ack, flags, payload=b""):
        segment=struct.pack("!HHIIBBHHH",port,client_port,seq&MASK,ack&MASK,
                            0x50,flags,4096,0,0)+payload
        pseudo=TCP_IP+LOCAL+struct.pack("!BBH",0,6,len(segment))
        segment=segment[:16]+struct.pack("!H",checksum(pseudo+segment))+segment[18:]
        return ipv4(mac,TCP_IP,LOCAL,6,segment)

    def override(self, frame):
        if len(frame)<14:
            return None
        mac, ethertype=frame[6:12],frame[12:14]
        p=frame[14:]
        if ethertype==b"\x08\x06" and len(p)>=28 and p[6:8]==b"\0\1" and p[24:28]==TCP_IP:
            self.arp += 1
            return (mac+ROUTER_MAC+ethertype+p[:6]+b"\0\2"+
                    ROUTER_MAC+TCP_IP+mac+p[14:18]).ljust(60,b"\0")
        if ethertype!=b"\x08\x00" or len(p)<28 or p[0]!=0x45:
            return None
        length=int.from_bytes(p[2:4],"big")
        if length>len(p) or length<28:
            return None
        if p[9]==17 and p[16:20]==ROUTER_IP:
            source,port,size,_=struct.unpack("!HHHH",p[20:28])
            if port!=53 or size!=length-20:
                return None
            query=p[28:length]
            if query[12:]!=QUESTION:
                return None
            if len(query)<17 or query[4:12]!=bytes.fromhex("0001000000000000"):
                raise ValueError("invalid private DNS question")
            self.queries.append(QUESTION)
            answer=(query[:2]+bytes.fromhex("81800001000100000000")+QUESTION+
                    bytes.fromhex("c00c000100010000003c0004")+TCP_IP)
            udp=struct.pack("!HHHH",53,source,len(answer)+8,0)+answer
            return ipv4(mac,ROUTER_IP,p[12:16],17,udp)
        if p[9]!=6:
            return None
        if p[12:16]!=LOCAL or p[16:20]!=TCP_IP or length<40:
            raise ValueError("TCP escaped private endpoint")
        seg=p[20:length]
        source,port,seq,ack,offset,flags,window,csum,urgent=struct.unpack("!HHIIBBHHH",seg[:20])
        head=(offset>>4)*4
        if port not in (19000,19001) or head<20 or head>len(seg):
            raise ValueError("invalid TCP peer tuple or header")
        if checksum(LOCAL+TCP_IP+struct.pack("!BBH",0,6,len(seg))+seg):
            raise ValueError("TCP checksum mismatch")
        data=seg[head:]
        self.tcp_frames.append((port,flags,len(data)))
        flow=self.flows.get(port)
        if flags&2:
            if flags&16 or data or not 49152<=source<=65535:
                raise ValueError("unexpected SYN flags, payload or source port")
            if flow is None:
                isn=0x45670000+port
                flow={"client":source,"recv":(seq+1)&MASK,"isn":isn,
                      "send":isn+1,"data":bytearray(),"fin":False,"reset":False,
                      "last":None}
                self.flows[port]=flow
            elif source!=flow["client"] or ((seq+1)&MASK)!=flow["recv"]:
                raise ValueError("unexpected duplicate SYN")
            return self.tcp_reply(mac,port,source,flow["isn"],flow["recv"],0x12)
        if flow is None or source!=flow["client"]:
            raise ValueError("TCP before SYN")
        if flags&4:
            flow["reset"]=True
            return b""
        if data:
            if flow["last"] is not None and flow["last"][0]==seq:
                return flow["last"][1]
            if seq!=flow["recv"] or len(flow["data"])+len(data)>64:
                raise ValueError("unexpected TCP sequence or payload bound")
            flow["data"].extend(data)
            flow["recv"]=(seq+len(data))&MASK
            answer=bytes(x^0xa5 for x in data)
            frame=self.tcp_reply(mac,port,source,flow["send"],flow["recv"],0x18,answer)
            flow["send"]=(flow["send"]+len(answer))&MASK
            flow["last"]=(seq,frame)
            return frame
        if flags&1:
            if not flow["fin"]:
                if seq!=flow["recv"]:
                    raise ValueError("unexpected TCP FIN sequence")
                flow["recv"]=(seq+1)&MASK
                flow["fin"]=True
                flow["finseq"]=flow["send"]
                flow["send"]=(flow["send"]+1)&MASK
            return self.tcp_reply(mac,port,source,flow["finseq"],flow["recv"],0x11)
        return b""

    def complete(self):
        return (set(self.flows)=={19000,19001} and
                self.flows[19000]["fin"] and self.flows[19001]["reset"])

    def check(self):
        assert self.complete(), "missing normal FIN or cancelled RST"
        for i,port in enumerate((19000,19001)):
            if self.flows[port]["data"]!=bytes((13*n+i)&255 for n in range(64)):
                raise RuntimeError("incorrect private TCP application payload")


class Scenario:
    def __init__(self,binary,trusted,peer):
        self.binary=binary
        self.trusted=trusted
        self.peer=peer
        self.completed=Event()

    def prepare(self,disk,temp):
        self.vga=temp/"net-vga.bin"
        for folder in ("::/home/users","::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),folder],check=True)
        subprocess.run(["mcopy","-i",str(disk),self.binary,"::"+APP],check=True)

    def qemu_args(self,_temp):
        return ["-cpu","max,rdseed=on,hypervisor=on"]

    def exercise(self,_shot,qmp,type_text,key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            data=self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace").rstrip()
                             for i in range(0,len(data),80))
        def command(line):
            type_text(line)
            key("ret")
        def visible(text,timeout=20):
            try:
                wait(lambda: text in screen(),text,timeout)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
        def completed(marker):
            visible(marker,30)
            visible("finished with code 0")
        def clear():
            time.sleep(0.5)
            command("clear")
            wait(lambda: "finished with code" not in screen() and "@kos:" in screen(),
                 "fresh prompt after clear",10)
            time.sleep(0.3)
        command("run-kcc-user "+APP+" deny")
        completed("NET NO GRANT PASS")
        clear()
        if not self.trusted:
            command("run-net-private-user "+APP+" noseed")
            completed("NET NO SEED PASS")
        else:
            command("run-dns-user "+APP+" dns-only")
            completed("NET DNS ONLY PASS")
            clear()
            command("run-tcp-private-client "+APP+" tcp-only")
            completed("NET TCP ONLY PASS")
            clear()
            command("run-net-private-user "+APP+" both")
            completed("NET DNS TCP PASS")
            wait(self.peer.complete,"host observed FIN and cancelled RST",10)
        clear()
        command("adduser netguest labpass")
        visible("User added")
        command("su netguest labpass")
        visible("netguest@kos:")
        command("run-net-private-user "+APP+" both")
        visible("root foreground protected shell required")
        self.completed.set()


if __name__=="__main__":
    if len(sys.argv)!=3:
        raise SystemExit("usage: ring3_net_app_test.py <iso> <seed>")
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-net-app-build-") as work:
        binary=Path(work)/"n.uelf"
        build(binary,"net_app_probe.c")
        trusted_iso=authorized_iso(iso,Path(work))
        for cpu in (1,4):
            os.environ["KOS_QEMU_CPUS"]=str(cpu)
            for trusted in (False,True):
                peer=Peer()
                scenario=Scenario(binary,trusted,peer)
                fallback=[]
                with tempfile.TemporaryDirectory(prefix="kos-net-app-vm-") as vm, \
                     trace_fixture(dns_queries=fallback,guest_completed=scenario.completed,
                                   frame_override=peer.override) as (fd,_):
                    try:
                        run(trusted_iso if trusted else iso,seed,False,Path(vm),trace_fd=fd,scenario=scenario)
                    except Exception:
                        print(f"Private peer diagnostics: ARP={peer.arp} TCP={peer.tcp_frames} DNS={len(peer.queries)}",file=sys.stderr,flush=True)
                        raise
                if trusted:
                    peer.check()
                    if len(peer.queries)<2 or set(fallback)!={ROUTE,MISSING}:
                        raise RuntimeError("unexpected private DNS wire evidence")
                elif peer.queries or fallback or peer.tcp_frames or peer.arp:
                    raise RuntimeError("network traffic without grant/seed")
                print(f"Combined private DNS/TCP: PASS ({cpu} vCPU, {'separate grants, DNS to TCP, FIN/cancel' if trusted else 'denials, no DNS/TCP frames'})",flush=True)
