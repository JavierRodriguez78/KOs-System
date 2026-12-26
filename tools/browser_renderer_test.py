#!/usr/bin/env python3
"""Real Ring 3, isolated document worker and broker recovery in QEMU."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from browser_runtime_test import build
from context_menu_test import wait
from shell_scrollback_test import run, glyph_text_origin, submit_terminal_command

class Scenario:
    def __init__(self, binary, graphical):
        self.binary = binary
        self.graphical = graphical

    def prepare(self, disk, temp):
        self.vga = temp / "renderer-vga.bin"
        for folder in ("::/home/users", "::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),folder],check=True)
        subprocess.run(["mcopy","-i",str(disk),str(self.binary),"::/home/users/0/deny.uelf"],check=True)

    def qemu_args(self, _temp):
        return []

    def exercise(self, shot, qmp, type_text, key):
        def screen():
            qmp("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            data=self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace") for i in range(0,len(data),80))
        def visible(text,timeout=30):
            if self.graphical:
                wait(lambda:glyph_text_origin(shot(),text) or glyph_text_origin(shot(),text[1:]),text,timeout)
            else:
                try:
                    wait(lambda:text in screen(),text,timeout)
                except RuntimeError as err:
                    raise RuntimeError(screen()) from err
        first = None
        if self.graphical:
            # Keep the pointer off the text and wait for a live shell prompt,
            # rather than racing the desktop focus transition after login.
            qmp("input-send-event", events=[
                {"type":"abs","data":{"axis":"x","value":0}},
                {"type":"abs","data":{"axis":"y","value":0}}])
            def tab():
                w,_,rgb=shot()
                at=rgb.find(bytes.fromhex("5eead4")*115)
                return (at//3%w,at//3//w) if at>=0 and at%3==0 else None
            first=wait(tab,"renderer terminal tab",30)
        def command(line):
            if self.graphical:
                submit_terminal_command(shot,type_text,key,first,0,line)
            else:
                type_text(line)
                key("ret")
        command("run-kcc-user /home/users/0/deny.uelf")
        visible("WEB UNGRANTED REPLY DENIED")
        command("web-render-lab")
        visible("WEB RENDER ISOLATION PASS",60)
        command("echo renderready")
        if not self.graphical:
            wait(lambda:any(line.startswith("renderready") for line in screen().splitlines()),
                 "shell executed echo after renderer recovery",20)
        else:
            visible("renderready")
        if self.graphical:
            # The typed echo marker can be visible before the shell finishes.
            time.sleep(0.8)
            command("browser")
            wait(lambda: glyph_text_origin(shot(),"Start page",bytes.fromhex("7cead9"),1),
                 "browser opens after renderer failure",25)

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:]]
    with tempfile.TemporaryDirectory(prefix="kos-renderer-") as root:
        binary=Path(root)/"deny.uelf"
        build(binary,"web_renderer_denied_probe.c")
        for cpu in (1,4):
            os.environ["KOS_QEMU_CPUS"]=str(cpu)
            for graphical in (False,True):
                if os.environ.get("KOS_RENDERER_GUI_ONLY") and not graphical:
                    continue
                if os.environ.get("KOS_RENDERER_TEXT_ONLY") and graphical:
                    continue
                with tempfile.TemporaryDirectory(prefix="kos-renderer-vm-") as temp:
                    run(iso,seed,graphical,Path(temp),scenario=Scenario(binary,graphical))
                print(f"Web renderer isolation: PASS ({cpu} vCPU, {'graphical' if graphical else 'text'}; no role forgery, policy, document isolation, fault/timeout recovery)",flush=True)
