#!/usr/bin/env python3
"""Portcheck on simulated on-link and routed Ethernet; no external traffic."""
from pathlib import Path
import os
import subprocess
import time
import struct
import sys
import tempfile
from threading import Event
sys.dont_write_bytecode = True
from ring3_net_app_test import Peer, LOCAL, MASK, checksum, trace_fixture, ROUTER_MAC, ROUTER_IP
from browser_entropy_test import authorized_iso
from shell_scrollback_test import (run, glyph_text_origin, TAB_ACCENT, TAB_WIDTH,
                                   focused_terminal_input, submit_terminal_command, vga_text)
from context_menu_test import wait

DEFAULT_PORTS=(21,22,23,25,53,80,110,111,135,139,143,389,443,445,465,587,
               631,636,993,995,1433,2049,3306,3389,5432,5900,6379,8000,8080,8443,8888,9090)
class Fixture(Peer):
    def __init__(self, routed=False, expanded=False):
        super().__init__(web=routed)
        self.routed = routed
        self.gateway_arp = 0
        self.ports = DEFAULT_PORTS if expanded else (22, 23, 443)
        self.probed=set()
        self.sent = False
        self.closed = False
        self.silent = False

    def override(self, frame):
        p = frame[14:]
        if frame[12:14] == b"\x08\x06" and p[6:8] == b"\0\1" and p[24:28] == ROUTER_IP:
            self.gateway_arp += 1
        if frame[12:14] != b"\x08\x00" or len(p) < 40 or p[9] != 6:
            return super().override(frame)
        mac = frame[6:12]
        seg = p[20:int.from_bytes(p[2:4], "big")]
        source, port, seq, ack, offset, flags, *_ = struct.unpack("!HHIIBBHHH", seg[:20])
        assert p[12:16] == LOCAL and p[16:20] == self.ip and port in self.ports
        if self.routed:
            assert frame[:6] == ROUTER_MAC, "public target must use gateway MAC"
        assert checksum(LOCAL+self.ip+struct.pack("!BBH",0,6,len(seg))+seg)==0
        assert len(seg)==(offset>>4)*4, "unexpected application payload"
        if flags&2:self.probed.add(port)
        if port not in (22,443):
            if flags & 2:
                self.closed = True
                return self.tcp_reply(mac, port, source, 0, seq+1, 0x14)
            return b""
        if port == 443:
            if flags & 2:
                self.silent = True
            return b""
        result = super().override(frame)
        if flags == 0x10 and not self.sent:
            flow = self.flows[port]
            banner = b"SSH-2.0-OpenSSH_9.2p1 Debian-2+deb12u7\r\n"
            self.sent = True
            result = self.tcp_reply(mac, port, source, flow["send"], flow["recv"], 0x18, banner)
            flow["send"] = (flow["send"]+len(banner)) & MASK
        return result

class Scenario:
    def __init__(self, routed=False):
        self.completed = Event()
        self.target = "198.51.100.42" if routed else "10.0.2.100"

    def prepare(self, disk, temp):
        self.vga = temp/"portcheck-vga.bin"
        binary = temp/"portcheck.uelf"
        subprocess.run(["mcopy", "-i", str(disk), "::/BIN/portcheck.uelf", str(binary)], check=True)
        assert binary.read_bytes()[:7] == b"\x7fELF\x01\x01\x01", "missing protected ELF32"

    def qemu_args(self, _temp):
        return ["-cpu","max,rdseed=on,hypervisor=on"]

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        def visible(text,timeout=25):
            try:
                wait(lambda: text in screen(),text,timeout)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
        def command(line):
            prompt = "root@kos:/# "
            wait(lambda: screen().rstrip().endswith(prompt.rstrip()), "live root prompt")
            for end,ch in enumerate(line,1):
                type_text(ch)
                wait(lambda: screen().rstrip().endswith((prompt+line[:end]).rstrip()),
                     "exact command echo",5)
            key("ret")
        command(f"portcheck {self.target} 22 23 443")
        visible("Complete - Up/Down, Q exits")
        s=screen()
        for port,state,expected,observed in ((22,"OPEN","SSH/SFTP","SSH"),(23,"CLOSED","Telnet","-"),(443,"NO REPLY","HTTPS","-")):
            assert any(line.split()==[str(port),*state.split(),expected,observed] for line in s.splitlines()),s
        raw=self.vga.read_bytes()
        for word,color in (("OPEN",10),("CLOSED",12),("NO REPLY",14)):
            pos=raw[::2].find(word.encode())
            assert pos>=0 and raw[pos*2+1]&15==color, (word,color)
        assert "3 ports in " in s and ": 1 open, 1 closed, 1 no reply" in s, s
        assert "OS hint: Debian/Linux (SSH:22)" in s,s
        key("q")
        visible("Expected service is conventional")
        command("/bin/portcheck.uelf --text 10.1.2.3 80")
        visible("80 DENIED")
        visible("Denied: private target outside local subnet.")
        self.completed.set()

class GraphicalScenario(Scenario):
    # Wait for the real focused prompt instead of submitting a startup Enter.
    skip_boot_enter = True

    @staticmethod
    def focus(shot,qmp):
        def prompt():
            frame=shot();w,_,rgb=frame
            at=rgb.find(TAB_ACCENT*(TAB_WIDTH-1))
            if at<0:return None
            pos=(at//3%w,at//3//w)
            return pos if focused_terminal_input(frame,pos,0,"") else None
        qmp("input-send-event",events=[
            {"type":"abs","data":{"axis":"x","value":0}},
            {"type":"abs","data":{"axis":"y","value":0}}])
        return wait(prompt,"focused terminal")

    @staticmethod
    def client(frame):
        w,h,rgb=frame
        origin=glyph_text_origin(frame,"PORTCHECK | TCP diagnostics",bytes.fromhex("55ffff"),step_y=1)
        assert origin, "native title missing"
        x,y=origin[0]-8,origin[1]-4
        width=0
        while x+width<w and rgb[(y*w+x+width)*3:(y*w+x+width+1)*3]==bytes.fromhex("20344a"):
            width+=1
        assert width>=480, ("window did not expand",width)
        return x,y,width

    @staticmethod
    def crop(frame,x,y,w,h):
        sw,sh,rgb=frame
        assert 0<=x<=sw-w and 0<=y<=sh-h
        return w,h,b"".join(rgb[(r*sw+x)*3:(r*sw+x+w)*3] for r in range(y,y+h))

    def exercise(self, shot, qmp, type_text, key):
        def shown(word, colour):
            return glyph_text_origin(shot(), word, bytes.fromhex(colour), step_y=1)
        first=self.focus(shot,qmp)
        submit_terminal_command(shot,type_text,key,first,0,f"portcheck {self.target} 22 23 443")
        origin=wait(lambda:shown("PORTCHECK | TCP diagnostics","55ffff"),"native portcheck window",30)
        # A repeated Enter from the launching terminal may reach the newly
        # focused application. It must neither cancel the scan nor dismiss
        # its results; only Q/Esc or the close button may do that.
        key("ret")
        wait(lambda:shown("Complete - Q or Esc exits","55ffff"),"graphical completion",30)
        key("ret")
        wait(lambda:shown("OS hint: Debian/Linux (SSH:22)","55ffff"),"SSH OS hint",10)
        for word,colour in (("OPEN","55ff55"),("CLOSED","ff5555"),("NO REPLY","ffff55"),("SSH/SFTP","cbd5e1")):
            wait(lambda:shown(word,colour),word,10)
        # Native content uses the 8x8 font rather than the terminal's
        # duplicated 8x16 grid. The observed SSH greeting has its own column.
        frame=shot();x,y,width=self.client(frame)
        assert glyph_text_origin(self.crop(frame,x+320,y+71,112,8),"SSH",bytes.fromhex("cbd5e1"),step_y=1)==(0,0)
        qmp("screendump",filename=str(self.vga.parent/"portcheck-window.ppm"))
        key("q")
        wait(lambda:not shown("PORTCHECK | TCP diagnostics","55ffff"),"closed native window",15)
        wait(lambda:focused_terminal_input(shot(),first,0,""),"restored terminal",20)
        # No results are dumped to the graphical terminal when closing.
        assert not glyph_text_origin(shot(),"Expected service is conventional",bytes.fromhex("cbd5e1"))
        self.completed.set()


class ExpandedScenario(GraphicalScenario):
    def exercise(self,shot,qmp,type_text,key):
        def shown(word, colour="cbd5e1"):
            return glyph_text_origin(shot(),word,bytes.fromhex(colour),step_y=1)
        first=self.focus(shot,qmp)
        submit_terminal_command(shot,type_text,key,first,0,f"portcheck {self.target}")
        wait(lambda:shown("Complete - Q or Esc exits","55ffff"),"32 port completion",90)
        wait(lambda:shown("1-32/32","8899ac"),"all ports in one view",20)
        wait(lambda:shown("OS hint: Debian/Linux (SSH:22)","55ffff"),"OS hint",20)
        # One screenshot, no scrolling: verify each of the 32 visible port
        # numbers and the state of every row, including the last one.
        frame=shot()
        x,y,width=self.client(frame)
        footer=glyph_text_origin(frame,"OS hint: Debian/Linux (SSH:22)",bytes.fromhex("55ffff"),step_y=1)
        assert footer
        height=footer[1]-y+32
        pitch=max(9,min(14,(height-34-71)//32))
        assert height>=71+32*pitch+34, (width,height,pitch)
        assert width<=800 and height<=600, (width,height)
        for i,port in enumerate(DEFAULT_PORTS):
            ry=y+71+i*pitch
            assert glyph_text_origin(self.crop(frame,x+4,ry,40,8),str(port),bytes.fromhex("cbd5e1"),step_y=1)==(0,0),port
            state,colour=("OPEN","55ff55") if port==22 else ("NO REPLY","ffff55") if port==443 else ("CLOSED","ff5555")
            assert glyph_text_origin(self.crop(frame,x+64,ry,72,8),state,bytes.fromhex(colour),step_y=1)==(0,0),(port,state)
        qmp("screendump",filename=str(self.vga.parent/"portcheck-all-32.ppm"))
        key("pgdn");key("down")
        assert shown("1-32/32","8899ac"), "fully visible list must not scroll"
        print(f"Native Portcheck: all 32 rows visible at {width}x{height}",flush=True)
        key("q");wait(lambda:focused_terminal_input(shot(),first,0,""),"restored terminal",20)
        self.completed.set()

class ExpandedTextScenario(Scenario):
    def exercise(self,_shot,qmp,type_text,key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        wait(lambda:screen().rstrip().endswith("root@kos:/#"),"root prompt")
        # A malformed list must stop before any probe.
        type_text(f"portcheck {self.target} 22,22");key("ret")
        wait(lambda:"invalid, duplicate or excessive ports" in screen(),"reject duplicate",20)
        wait(lambda:screen().rstrip().endswith("root@kos:/#"),"root prompt")
        type_text("clear");key("ret")
        wait(lambda:"invalid, duplicate" not in screen() and "@kos:" in screen(),"fresh prompt")
        type_text(f"portcheck {self.target} 21,22,23,25,53,80,110,111,135,139,143,389,443,445,465,587 631,636,993,995,1433,2049,3306,3389,5432,5900,6379,8000,8080,8443,8888,9090")
        key("ret")
        wait(lambda:"Complete - Up/Down, Q exits" in screen(),"32 ports completed",90)
        assert "OS hint: Debian/Linux (SSH:22)" in screen(),screen()
        assert "9090" in screen(),screen()
        key("pgup");key("pgup")
        wait(lambda:"SSH/SFTP" in screen(),"first rows after pageup",20)
        key("q");wait(lambda:"32 ports in " in screen() and "1 open, 30 closed, 1 no reply" in screen(),"exact summary",30)
        self.completed.set()

class CancelScenario(GraphicalScenario):
    def __init__(self,fixture):
        super().__init__(True)
        self.fixture=fixture

    def exercise(self,shot,qmp,type_text,key):
        first=self.focus(shot,qmp)
        # One deliberately silent port followed by an open port. Closing
        # while the first is pending must prevent the next SYN.
        submit_terminal_command(shot,type_text,key,first,0,f"portcheck {self.target} 443 22")
        def checking():
            frame=shot()
            origin=glyph_text_origin(frame,"PORTCHECK | TCP diagnostics",bytes.fromhex("55ffff"),step_y=1)
            active=glyph_text_origin(frame,"CHECKING",bytes.fromhex("55ffff"),step_y=1)
            return origin if origin and active and self.fixture.silent else None
        x,y=wait(checking,"native window checking silent port",25)
        # Derive the close button from the actual client geometry, not
        # the previous fixed 320 pixel width.
        frame=shot();w,h,_=frame
        x,y,width=self.client(frame);x=x+width-10;y=y-10
        qmp("input-send-event",events=[
            {"type":"abs","data":{"axis":"x","value":round(x*32767/(w-1))}},
            {"type":"abs","data":{"axis":"y","value":round(y*32767/(h-1))}}])
        time.sleep(.10)
        for down in (True,False):
            qmp("input-send-event",events=[{"type":"btn","data":{"button":"left","down":down}}])
            time.sleep(.12)
        qmp("input-send-event",events=[
            {"type":"abs","data":{"axis":"x","value":0}},
            {"type":"abs","data":{"axis":"y","value":0}}])
        wait(lambda:not glyph_text_origin(shot(),"PORTCHECK | TCP diagnostics",bytes.fromhex("55ffff"),step_y=1),
             "close-button cancelled native window",15)
        wait(lambda:focused_terminal_input(shot(),first,0,""),"terminal after cancellation",20)
        self.completed.set()


class IntegrityScenario(Scenario):
    def prepare(self, disk, temp):
        super().prepare(disk, temp)
        binary = temp/"portcheck.uelf"
        content = bytearray(binary.read_bytes())
        content[-1] ^= 1
        binary.write_bytes(content)
        subprocess.run(["mcopy", "-o", "-i", str(disk), str(binary), "::/BIN/portcheck.uelf"], check=True)

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace") for i in range(0,len(data),80))
        def command(line, marker):
            type_text(line)
            key("ret")
            wait(lambda: marker in screen(), marker, 25)
            wait(lambda: screen().rstrip().endswith("root@kos:/#"), "fresh shell prompt", 15)
        command("portcheck --help", "install matching /bin/portcheck.uelf")
        # Clear prior text so the absolute-path check cannot match the first
        # rejection. The private network grant is never reached.
        command("clear", "root@kos:/#")
        wait(lambda: "install matching" not in screen(), "cleared rejection")
        command("/bin/portcheck.uelf --help", "install matching /bin/portcheck.uelf")
        command("runuser tcp-abi-disabled", "TCP connect disabled PASS")
        command("runuser dns-abi-disabled", "DNS take disabled PASS")
        self.completed.set()

class ManifestScenario(Scenario):
    def __init__(self, missing=False):
        super().__init__()
        self.missing = missing

    def prepare(self, disk, temp):
        super().prepare(disk, temp)
        binary = temp/"portcheck.uelf"
        if self.missing:
            subprocess.run(["mdel","-i",str(disk),"::/BIN/portcheck.uelf"],check=True)
            return
        # Same bytes at a private homonym are not the trusted system image.
        for folder in ("::/HOME/USERS", "::/HOME/USERS/0"):
            check = subprocess.run(["mdir","-i",str(disk),folder],capture_output=True)
            if check.returncode:
                subprocess.run(["mmd","-i",str(disk),folder],check=True)
        subprocess.run(["mcopy","-i",str(disk),str(binary),"::/HOME/USERS/0/portcheck.uelf"],check=True)
        subprocess.run(["mcopy","-i",str(disk),str(binary),"::/BIN/PORTCHEC.ELF"],check=True)

    def exercise(self, _shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace") for i in range(0,len(data),80))
        def command(line, marker):
            type_text("clear")
            key("ret")
            wait(lambda: screen().rstrip().endswith("root@kos:/#") and marker not in screen(),
                 "cleared fresh shell", 20)
            type_text(line)
            key("ret")
            try:
                wait(lambda: marker in screen(), marker, 25)
                wait(lambda: screen().rstrip().endswith("root@kos:/#"), "finished command", 15)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
        marker = "install matching /bin/portcheck.uelf" if self.missing else "Execution: Ring 3 (CPL3)"
        command("portcheck --help", marker)
        command("/bin/portcheck.uelf --help", marker)
        if not self.missing:
            command("/home/users/0/portcheck.uelf --help", "missing or unmarked KCC build")
            command("/bin/portchec.elf --help", "Ring 0 programs are disabled")
        self.completed.set()


if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="portcheck-test-") as root:
        trusted=authorized_iso(iso,Path(root))
        for cpu in (1,4):
            os.environ["KOS_QEMU_CPUS"]=str(cpu)
            for graphical in (False, True):
                if os.environ.get("PORTCHECK_GUI_ONLY") and not graphical:
                    continue
                for routed in (False, True):
                    fixture=Fixture(routed)
                    scenario=GraphicalScenario(routed) if graphical else Scenario(routed)
                    with tempfile.TemporaryDirectory(prefix="portcheck-vm-") as vm, trace_fixture(dns_queries=[],guest_completed=scenario.completed,frame_override=fixture.override) as (fd,_):
                        run(trusted,seed,graphical,Path(vm),trace_fd=fd,scenario=scenario)
                    assert fixture.sent and fixture.closed and fixture.silent
                    if routed: assert fixture.gateway_arp and not fixture.arp
                    print(f"Portcheck: PASS ({cpu} vCPU, {'native-window' if graphical else 'kcurses'}, {'routed' if routed else 'LAN'}, open/closed/no reply, passive SSH)",flush=True)
            for graphical in (False,True):
                if os.environ.get("PORTCHECK_GUI_ONLY") and not graphical:continue
                fixture=Fixture(False,expanded=True)
                scenario=ExpandedScenario(False) if graphical else ExpandedTextScenario(False)
                with tempfile.TemporaryDirectory(prefix="portcheck-expanded-") as vm, trace_fixture(dns_queries=[],guest_completed=scenario.completed,frame_override=fixture.override) as (fd,_):
                    run(trusted,seed,graphical,Path(vm),trace_fd=fd,scenario=scenario)
                assert fixture.probed==set(DEFAULT_PORTS),fixture.probed
                assert fixture.sent and fixture.closed and fixture.silent
                print(f"Expanded portcheck: PASS ({cpu} vCPU, {'native-window' if graphical else 'kcurses'}, 32 ports, OS hint, complete graphical view/text scroll)",flush=True)
            fixture=Fixture(True)
            scenario=CancelScenario(fixture)
            with tempfile.TemporaryDirectory(prefix="portcheck-cancel-") as vm, trace_fixture(dns_queries=[],guest_completed=scenario.completed,frame_override=fixture.override) as (fd,_):
                run(trusted,seed,True,Path(vm),trace_fd=fd,scenario=scenario)
            assert fixture.silent and not fixture.sent and 22 not in fixture.flows
            print(f"Portcheck native close-button cancellation: PASS ({cpu} vCPU, no next probe)",flush=True)
    for cpu in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpu)
        with tempfile.TemporaryDirectory(prefix="portcheck-integrity-") as vm:
            run(iso,seed,False,Path(vm),scenario=IntegrityScenario())
        print(f"Default portcheck integrity and ungranted TCP/DNS: PASS ({cpu} vCPU)",flush=True)
        for missing in (False, True):
            with tempfile.TemporaryDirectory(prefix="system-bin-manifest-") as vm:
                run(iso,seed,False,Path(vm),scenario=ManifestScenario(missing))
            print(f"System /bin {'missing' if missing else 'CPL3 and homonym/legacy rejection'}: PASS ({cpu} vCPU)",flush=True)
