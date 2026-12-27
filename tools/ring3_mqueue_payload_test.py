#!/usr/bin/env python3
"""Actual installed Ring 3 payload applets and independent targeted endpoints."""
import os,subprocess,sys,tempfile
from pathlib import Path
sys.dont_write_bytecode=True
from context_menu_test import wait
from browser_runtime_test import build
from shell_scrollback_test import (run,vga_text,TextProcessSession,glyph_text_origin,
                                    FG,submit_terminal_command,focused_terminal_input)
from ring3_net_gui_tabs import ProgressTabs
NAMES=("mqsend","mqrecv")
APP="/home/users/0/mqtest.uelf"

class Payload:
    skip_boot_enter=True
    def __init__(self,mode,probe):self.mode,self.probe=mode,probe
    def prepare(self,disk,work):
        self.vga=work/"vga"
        for n in NAMES:
            b=subprocess.check_output(["mtype","-i",str(disk),f"::/bin/{n}.uelf"])
            assert b[:7]==b"\x7fELF\x01\x01\x01" and b[16:20]==b"\x02\0\x03\0"
        if self.mode=="foreign":
            f=work/"foreign.uelf";f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            for n in NAMES:subprocess.run(["mcopy","-o","-i",str(disk),str(f),f"::/bin/{n}.uelf"],check=True)
            return
        for folder in ("::/home/users","::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),folder],check=True)
        subprocess.run(["mcopy","-i",str(disk),str(self.probe),"::"+APP],check=True)
    def qemu_args(self,_):return []
    def exercise(self,shot,q,type_text,key):
        def screen():
            q("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        if self.mode in ("text","foreign"):
            s=TextProcessSession(screen,type_text,key);cmd=s.command
            if self.mode=="foreign":
                for n in NAMES:
                    for command in (n,f"/bin/{n}.uelf"):cmd(command,f"install matching /bin/{n}.uelf")
                return
            cmd("mkmq q 2 4","Created queue: q")
            cmd('mqsend q 0 "ABCD"',"Sent 4 bytes (Ring 3)")
            cmd("/bin/mqsend.uelf q 0 xy","Sent 2 bytes (Ring 3)")
            cmd("mqsend q 0 z","queue full or no matching message")
            cmd("mqsend q 0 abcde","message too large")
            cmd("mqrecv q 2","message too large")
            cmd("mqueues","q: 2/2 msgs x 4 bytes")
            cmd("/bin/mqrecv.uelf q 4","Received 4 bytes from PID")
            assert "ABCD" in screen()
            cmd("mqrecv q","Received 2 bytes from PID")
            assert "xy" in screen()
            cmd("mqrecv q","no matching message")
            cmd("mqrecv q --wait 100","timed out")
            cmd("mkmq q2 2 1024","Created queue: q2")
            cmd("run-kcc-user "+APP+" abi","MQ PAYLOAD ABI PASS",100)
            cmd("mqueues","q2: 0/2 msgs x 1024 bytes")
            s.switch_to_user()
            cmd("mqsend q 0 hi","queue not found")
            cmd("mqrecv q","queue not found")
            cmd("mkmq q 1 4","Created queue: q")
            cmd("mqsend q 0 user","Sent 4 bytes")
            cmd("mqrecv q","Received 4 bytes from PID")
            assert "user" in screen()
            return
        tabs=ProgressTabs(shot,q,type_text,key);tabs.prepare_second()
        def visible(text,seconds=40):
            return wait(lambda:glyph_text_origin(shot(),text) or glyph_text_origin(shot(),text[1:]),text,seconds)
        def cmd(index,line,marker):
            tabs.select(index,prompt=True)
            origin=(tabs.x,tabs.y)
            submit_terminal_command(shot,type_text,key,origin,index,"clear")
            submit_terminal_command(shot,type_text,key,origin,index,line)
            visible(marker)
            wait(lambda:focused_terminal_input(shot(),origin,index,""),"queue command returned prompt",30)
        cmd(0,"mkmq q 2 32","Created queue: q")
        cmd(0,"mkmq qdrop 1 32","Created queue: qdrop")
        tabs.select(0,prompt=True);submit_terminal_command(shot,type_text,key,(tabs.x,tabs.y),0,"run-kcc-user "+APP+" wait")
        visible("MQ RECEIVER READY")
        cmd(1,"run-kcc-user "+APP+" send","MQ PEER CANNOT READ PASS")
        tabs.select(0);key("g");visible("MQ TARGETED EXACT PASS")
        wait(lambda:focused_terminal_input(shot(),(tabs.x,tabs.y),0,""),"receiver reaped",40)
        cmd(1,"mqueues","qdrop: 0/1 msgs x 32 bytes")
        cmd(1,"run-kcc-user "+APP+" stale","MQ REAP RELEASE PASS")
        # A waiting frontend must be cancellable without consuming a message.
        tabs.select(0,prompt=True);submit_terminal_command(shot,type_text,key,(tabs.x,tabs.y),0,"mqrecv q --wait 30000")
        visible("Waiting for message")
        tabs.select(0);key("esc");visible("mqrecv: cancelled")
        wait(lambda:focused_terminal_input(shot(),(tabs.x,tabs.y),0,""),"cancel returned prompt",40)
        cmd(1,"mqsend q 0 exact","Sent 5 bytes")
        cmd(1,"mqrecv q","Received 5 bytes from PID")
        visible("exact")
        # Desktop login is global, not an independent identity per tab.
        # Neither verified session frontend can mutate it from a GUI shell.
        cmd(0,"su user","authenticated text shell required")
        cmd(1,"/bin/logout.uelf","authenticated text shell required")
        cmd(1,"mqueues","qdrop: 0/1 msgs x 32 bytes")
        # Prove the second cancellation control independently.
        tabs.select(0,prompt=True)
        submit_terminal_command(shot,type_text,key,(tabs.x,tabs.y),0,"clear")
        submit_terminal_command(shot,type_text,key,(tabs.x,tabs.y),0,"mqrecv q --wait 30000")
        visible("Waiting for message")
        key("q");visible("mqrecv: cancelled")
        wait(lambda:focused_terminal_input(shot(),(tabs.x,tabs.y),0,""),"q cancel returned prompt",40)

if __name__=="__main__":
    iso,seed=map(Path,sys.argv[1:3])
    modes=[sys.argv[3]] if len(sys.argv)==4 else ["text","gui","foreign"]
    with tempfile.TemporaryDirectory(prefix="kos-mq-payload-build-") as root:
        probe=Path(root)/"mqtest.uelf";build(probe,"mqueue_payload_probe.c")
        for mode in modes:
            assert mode in ("text","gui","foreign")
            with tempfile.TemporaryDirectory(prefix="kos-mq-payload-vm-") as d:
                run(iso,seed,mode=="gui",Path(d),scenario=Payload(mode,probe))
            print(f"Mqueue payload: PASS ({os.environ.get('KOS_QEMU_CPUS','2')} vCPU, {mode})",flush=True)
