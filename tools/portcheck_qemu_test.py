#!/usr/bin/env python3
"""Portcheck on a private, simulated Ethernet segment; no external traffic."""
from pathlib import Path
import os
import subprocess
import struct
import sys
import tempfile
from threading import Event
sys.dont_write_bytecode = True
from ring3_net_app_test import Peer, LOCAL, MASK, checksum, trace_fixture
from browser_entropy_test import authorized_iso
from shell_scrollback_test import run, glyph_text_origin
from context_menu_test import wait

class Fixture(Peer):
    def __init__(self):
        super().__init__()
        self.ports = (22, 23, 443)
        self.sent = False
        self.closed = False
        self.silent = False

    def override(self, frame):
        p = frame[14:]
        if frame[12:14] != b"\x08\x00" or len(p) < 40 or p[9] != 6:
            return super().override(frame)
        mac = frame[6:12]
        seg = p[20:int.from_bytes(p[2:4], "big")]
        source, port, seq, ack, offset, flags, *_ = struct.unpack("!HHIIBBHHH", seg[:20])
        assert p[12:16] == LOCAL and p[16:20] == self.ip and port in self.ports
        assert checksum(LOCAL+self.ip+struct.pack("!BBH",0,6,len(seg))+seg)==0
        assert len(seg)==(offset>>4)*4, "unexpected application payload"
        if port == 23:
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
            banner = b"SSH-2.0-KOsFixture\r\n"
            self.sent = True
            result = self.tcp_reply(mac, port, source, flow["send"], flow["recv"], 0x18, banner)
            flow["send"] = (flow["send"]+len(banner)) & MASK
        return result

class Scenario:
    def __init__(self):
        self.completed = Event()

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
            data = self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace") for i in range(0,len(data),80))
        def visible(text,timeout=25):
            try:
                wait(lambda: text in screen(),text,timeout)
            except RuntimeError as err:
                raise RuntimeError(screen()) from err
        def command(line):
            type_text(line)
            key("ret")
        command("portcheck 10.0.2.100 22 23 443")
        visible("Complete - Up/Down, Q exits")
        s=screen()
        for port,state,expected,observed in ((22,"OPEN","SSH/SFTP","SSH"),(23,"CLOSED","Telnet","-"),(443,"NO REPLY","HTTPS","-")):
            assert any(line.split()==[str(port),*state.split(),expected,observed] for line in s.splitlines()),s
        raw=self.vga.read_bytes()
        for word,color in (("OPEN",10),("CLOSED",12),("NO REPLY",14)):
            pos=raw[::2].find(word.encode())
            assert pos>=0 and raw[pos*2+1]&15==color, (word,color)
        assert "3 ports in " in s and ": 1 open, 1 closed, 1 no reply" in s, s
        key("q")
        visible("Expected service is conventional")
        command("/bin/portcheck.uelf --text 8.8.8.8 80")
        visible("80 DENIED")
        visible("8.8.8.8 is not a private address; network 10.0.2.0/24")
        self.completed.set()

class GraphicalScenario(Scenario):
    def exercise(self, shot, _qmp, type_text, key):
        def shown(word, colour):
            return glyph_text_origin(shot(), word, bytes.fromhex(colour))
        type_text("portcheck 10.0.2.100 22 23 443")
        key("ret")
        wait(lambda: shown("Complete - Up/Down, Q exits", "55ffff"), "graphical completion", 30)
        for word, colour in (("OPEN","55ff55"),("CLOSED","ff5555"),("NO REPLY","ffff55"),("SSH/SFTP","cbd5e1")):
            wait(lambda: shown(word,colour),word,10)
        key("q")
        wait(lambda: not shown("Complete - Up/Down, Q exits", "55ffff"),"restored terminal",15)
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
                fixture=Fixture()
                scenario=GraphicalScenario() if graphical else Scenario()
                with tempfile.TemporaryDirectory(prefix="portcheck-vm-") as vm, trace_fixture(dns_queries=[],guest_completed=scenario.completed,frame_override=fixture.override) as (fd,_):
                    run(trusted,seed,graphical,Path(vm),trace_fd=fd,scenario=scenario)
                assert fixture.sent and fixture.closed and fixture.silent
                print(f"Portcheck kcurses: PASS ({cpu} vCPU, {'graphical' if graphical else 'text'}, open/closed/no reply, passive SSH)",flush=True)
    for cpu in (1, 4):
        os.environ["KOS_QEMU_CPUS"] = str(cpu)
        with tempfile.TemporaryDirectory(prefix="portcheck-integrity-") as vm:
            run(iso,seed,False,Path(vm),scenario=IntegrityScenario())
        print(f"Default portcheck integrity and ungranted TCP/DNS: PASS ({cpu} vCPU)",flush=True)
        for missing in (False, True):
            with tempfile.TemporaryDirectory(prefix="system-bin-manifest-") as vm:
                run(iso,seed,False,Path(vm),scenario=ManifestScenario(missing))
            print(f"System /bin {'missing' if missing else 'CPL3 and homonym/legacy rejection'}: PASS ({cpu} vCPU)",flush=True)
