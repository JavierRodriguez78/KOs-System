#!/usr/bin/env python3
"""Verified whoami ELF in both consoles with real authenticated identities."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
sys.dont_write_bytecode=True
from browser_runtime_test import build
from context_menu_test import wait, pixel
from shell_scrollback_test import (run, vga_text, TextProcessSession, ROOT_PROMPT,
    FG, GLYPHS, glyph_text_origin, focused_terminal_input, submit_terminal_command)

class Whoami:
    skip_boot_enter=True
    def __init__(self,mode):
        self.mode=mode
        if mode=="gui-user":self.graphical_login_keys=("down","tab",*"user","ret")
    def prepare(self,disk,work):
        self.vga=work/"vga"
        binary=subprocess.check_output(["mtype","-i",str(disk),"::/bin/whoami.uelf"])
        assert binary[:7]==b"\x7fELF\x01\x01\x01" and binary[16:20]==b"\x02\0\x03\0"
        if self.mode=="foreign":
            f=work/"foreign.uelf"
            f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(f),"::/bin/whoami.uelf"],check=True)
        if self.mode=="text":
            probe=work/"identity.uelf"
            build(probe,"identity_probe.c")
            for folder in ("::/home/users","::/home/users/0","::/home/users/1001"):
                if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                    subprocess.run(["mmd","-i",str(disk),folder],check=True)
            for uid in (0,1001):
                subprocess.run(["mcopy","-i",str(disk),str(probe),f"::/home/users/{uid}/identity.uelf"],check=True)
    def qemu_args(self,_):return []
    def exercise(self,shot,q,type_text,key):
        def screen():
            q("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        if self.mode in ("text","foreign"):
            s=TextProcessSession(screen,type_text,key)
            if self.mode=="foreign":
                for cmd in ("whoami","/bin/whoami.uelf"):
                    s.command(cmd,"install matching /bin/whoami.uelf")
                return
            for name,uid in (("root",0),("user",1001)):
                if uid:s.switch_to_user()
                for cmd in ("whoami","/bin/whoami.uelf"):
                    s.command(cmd,name)
                    assert screen().splitlines()[1]==name,screen()
                s.command("whoami "+("root" if uid else "user"),"Usage: whoami")
                s.command(f"run-kcc-user /home/users/{uid}/identity.uelf {name}","SELF IDENTITY ABI PASS",60)
            return
        name="user" if self.mode=="gui-user" else "root"
        prompt="user@kos:/$ " if name=="user" else ROOT_PROMPT
        def tab():
            w,_,p=shot();n=p.find(bytes.fromhex("5eead4")*115)
            return (n//3%w,n//3//w) if n>=0 and n%3==0 else None
        first=wait(tab,"active terminal")
        # Match the exact foreground-only output row immediately after the
        # echoed command; the account in the coloured prompt cannot satisfy it.
        def output(frame,expected):
            x,y=first;left=x-1
            origin=glyph_text_origin(frame,expected[1:],FG)
            if not origin or origin[0]!=left+8:return False
            gy=origin[1]
            if gy<y+2 or (gy-y-2)%16:return False
            for col,ch in enumerate(expected):
                glyph=GLYPHS[ord(ch)-32]
                for r in range(16):
                    for b in range(1 if col==0 else 0,8):
                        if (pixel(frame,left+col*8+b,gy+r)==FG)!=bool(glyph[r//2]&(1<<b)):
                            return False
            return all(pixel(frame,left+len(expected)*8+b,gy+r)!=FG
                       for b in range(8) for r in range(16))
        for cmd,expected in (("whoami",name),("/bin/whoami.uelf",name),("whoami other","Usage: whoami")):
            submit_terminal_command(shot,type_text,key,first,0,"clear",prompt=prompt)
            submit_terminal_command(shot,type_text,key,first,0,cmd,prompt=prompt)
            try:
                wait(lambda:output(shot(),expected),"exact whoami output: "+expected,30)
            except RuntimeError:
                frame=shot()
                print("tab",first,"output suffix",glyph_text_origin(frame,expected[1:],FG),flush=True)
                w,h,data=frame
                debug=os.environ.get("KOS_WHOAMI_TEST_DEBUG")
                if debug:Path(debug).write_bytes(f"P6\n{w} {h}\n255\n".encode()+data)
                raise
            wait(lambda:focused_terminal_input(shot(),first,0,"",prompt=prompt),"restored prompt",30)

if __name__=="__main__":
    iso,seed=map(Path,sys.argv[1:3])
    modes=[sys.argv[3]] if len(sys.argv)==4 else ["text","gui","gui-user","foreign"]
    for mode in modes:
        assert mode in ("text","gui","gui-user","foreign")
        with tempfile.TemporaryDirectory(prefix="kos-whoami-") as directory:
            run(iso,seed,mode.startswith("gui"),Path(directory),scenario=Whoami(mode))
        print(f"Whoami: PASS ({os.environ.get('KOS_QEMU_CPUS','2')} vCPU, {mode})",flush=True)
