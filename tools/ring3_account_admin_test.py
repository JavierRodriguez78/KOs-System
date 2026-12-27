#!/usr/bin/env python3
"""Real hidden foreground secrets and authenticated account administration."""
import os,sys,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import create_account
from browser_runtime_test import build
from context_menu_test import wait
from shell_scrollback_test import run,vga_text,FG,glyph_text_origin,focused_terminal_input,submit_terminal_command
class Account:
    skip_boot_enter=True
    persist_scratch=True # only the disposable copy created by run(), never seed
    def __init__(self,mode):
        self.mode=mode
        if mode=="gui-user":self.graphical_login_keys=("down","tab",*"user","ret")
    def prepare(self,disk,root):
        self.vga=root/"vga"
        for binary in ("adduser","passwd","su","logout"):
            data=subprocess.check_output(["mtype","-i",str(disk),"::/bin/"+binary+".uelf"])
            assert data[:7]==b"\x7fELF\x01\x01\x01" and data[16:20]==b"\x02\0\x03\0"
        if self.mode=="foreign":
            probe=root/"probe.uelf";build(probe,"account_admin_probe.c")
            for folder in ("::/home/users","::/home/users/0"):
                if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                    subprocess.run(["mmd","-i",str(disk),folder],check=True)
            subprocess.run(["mcopy","-i",str(disk),str(probe),"::/home/users/0/adduser.uelf"],check=True)
            for binary in ("passwd","su","logout"):
                subprocess.run(["mcopy","-o","-i",str(disk),str(probe),"::/bin/"+binary+".uelf"],check=True)
    def qemu_args(self,_):return []
    def exercise(self,shot,q,type_text,key):
        def screen():
            q("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        def send(s):type_text(s);key("ret")
        def see(s):return wait(lambda:s in screen(),s,30)
        if self.mode in ("text","foreign"):
            see("root@kos:")
            if self.mode=="foreign":
                send("run-kcc-user /home/users/0/adduser.uelf");see("UNGRANTED ACCOUNT ABI DENIED")
                send("/bin/passwd.uelf");see("install matching /bin/passwd.uelf")
                for binary,args in (("su"," root"),("logout","")):
                    wait(lambda:screen().rstrip().endswith("#"),"still root",30)
                    send("/bin/"+binary+".uelf"+args);see("install matching /bin/"+binary+".uelf")
                wait(lambda:screen().rstrip().endswith("#"),"still root",30)
                return
            send("cat /etc/users.cfg");see("access denied")
            send("clear");wait(lambda:"access denied" not in screen(),"fresh root")
            send("adduser abandoned");see("New password:")
            type_text("cancelthis");key("esc");see("cancelled")
            assert "cancelthis" not in screen()
            create_account(send,screen,"accttest","hiddenfirst")
            send("clear");wait(lambda:screen().splitlines()[0].startswith("root@kos:"),"fresh root")
            send("su accttest extra");see("Usage: su NAME")
            wait(lambda:screen().rstrip().endswith("#"),"legacy syntax denied")
            send("clear");wait(lambda:screen().splitlines()[0].startswith("root@kos:"),"fresh root")
            send("su accttest");see("Password:")
            type_text("suinvalid")
            assert "suinvalid" not in screen()
            key("ret");see("Authentication failed")
            wait(lambda:screen().rstrip().endswith("#"),"still root")
            send("clear");wait(lambda:"Authentication failed" not in screen(),"fresh root")
            send("su accttest");see("Password:")
            type_text("cancelthis");key("esc");see("cancelled")
            wait(lambda:screen().rstrip().endswith("#"),"still root after cancel")
            send("clear");wait(lambda:"cancelled" not in screen(),"fresh root")
            send("/bin/su.uelf accttest");see("Password:")
            type_text("hiddenfirst");assert "hiddenfirst" not in screen()
            key("ret");see("accttest@kos:")
            send("clear");wait(lambda:screen().splitlines()[0].startswith("accttest@kos:"),"fresh user prompt")
            send("adduser other");see("permission denied")
            send("clear");wait(lambda:"permission denied" not in screen(),"clear denial")
            send("passwd root");see("permission denied")
            send("clear");wait(lambda:"permission denied" not in screen(),"clear denial")
            send("passwd");see("Current password:")
            send("wrongold");see("New password:")
            send("notchanged");see("Repeat password:")
            send("notchanged");see("operation failed")
            send("clear");wait(lambda:"operation failed" not in screen(),"fresh passwd")
            send("/bin/passwd.uelf");see("Current password:")
            send("hiddenfirst");see("New password:")
            send("hiddensecond");see("Repeat password:")
            send("hiddensecond");see("Password updated")
            assert "hiddenfirst" not in screen() and "hiddensecond" not in screen()
            send("clear");wait(lambda:screen().splitlines()[0].startswith("accttest@kos:"),"fresh user")
            send("mkmq sessq");see("Created queue: sessq")
            wait(lambda:screen().rstrip().endswith("$"),"queue created and prompt restored",30)
            send("mkpipe sessp");see("Created pipe: sessp")
            wait(lambda:screen().rstrip().endswith("$"),"pipe created and prompt restored",30)
            send("cpuload 1 90");see("1 background threads for 90 s")
            wait(lambda:screen().rstrip().endswith("$"),"worker created and prompt restored",30)
            send("ps");see("Own Ring 3 processes | UID 1002 | count 2")
            wait(lambda:screen().rstrip().endswith("$"),"worker visible in owning session",30)
            send("/bin/logout.uelf");see("KOS login:")
            send("accttest");see("Password:")
            send("hiddenfirst");see("Login incorrect")
            send("accttest");see("Password:")
            send("hiddensecond");see("accttest@kos:")
            send("clear");wait(lambda:screen().splitlines()[0].startswith("accttest@kos:"),"fresh relogin")
            send("mqueues");see("Own session queues (Ring 3): 0/8")
            wait(lambda:screen().rstrip().endswith("$"),"queue command returned",30)
            send("pipes");see("Own session pipes (Ring 3): 0/8")
            wait(lambda:screen().rstrip().endswith("$"),"pipe command returned",30)
            send("ps");see("Own Ring 3 processes | UID 1002 | count 1")
            wait(lambda:screen().rstrip().endswith("$"),"logged-out worker was retired",30)
            return
        user=self.mode=="gui-user";prompt="user@kos:/$ " if user else "root@kos:/# "
        def tab():
            w,_,p=shot();n=p.find(bytes.fromhex("5eead4")*115)
            return (n//3%w,n//3//w) if n>=0 and n%3==0 else None
        first=wait(tab,"terminal tab")
        def cmd(s):submit_terminal_command(shot,type_text,key,first,0,s,prompt=prompt)
        def shown(s):
            try:return wait(lambda:glyph_text_origin(shot(),s[1:],FG),s,30)
            except RuntimeError:
                frame=shot();w,h,rgb=frame
                path=os.environ.get("KOS_ACCOUNT_SCREEN")
                if path:Path(path).write_bytes(f"P6\n{w} {h}\n255\n".encode()+rgb)
                raise
        def hidden(s):
            type_text(s)
            assert not glyph_text_origin(shot(),s,FG),"password echoed"
            key("ret")
        if user:
            cmd("adduser other");shown("permission denied")
            wait(lambda:focused_terminal_input(shot(),first,0,"",prompt=prompt),"restored prompt",30)
            cmd("clear");cmd("passwd");shown("Current password:")
            hidden("user")
        else:
            cmd("/bin/adduser.uelf acctgui")
        shown("New password:");hidden("guisecret")
        shown("Repeat password:");hidden("guisecret")
        shown("Password updated" if user else "User added")
        assert not glyph_text_origin(shot(),"guisecret",FG)
        wait(lambda:focused_terminal_input(shot(),first,0,"",prompt=prompt),"restored prompt",30)
        key("pgup");assert not glyph_text_origin(shot(),"guisecret",FG)
if __name__=="__main__":
    iso,seed=map(Path,sys.argv[1:3])
    modes=[sys.argv[3]] if len(sys.argv)==4 else ["text","gui","gui-user","foreign"]
    for mode in modes:
        with tempfile.TemporaryDirectory(prefix="kos-account-") as work:
            p=Path(work)
            run(iso,seed,mode.startswith("gui"),p,scenario=Account(mode))
            serial=(p/"serial.log").read_bytes()
            assert all(s not in serial for s in (b"hiddenfirst",b"hiddensecond",b"guisecret",b"cancelthis",b"wrongold",b"notchanged",b"suinvalid"))
            if mode=="text":
                records=subprocess.check_output(["mtype","-i",str(p/"scratch.img"),"::/ETC/USERS.CFG"]).decode().splitlines()
                assert len([r for r in records if r.startswith("accttest:")])==1
                assert not any(r.startswith("abandoned:") for r in records)
                assert len(next(r for r in records if r.startswith("accttest:")).split(":"))==6
                assert all(s not in "\n".join(records) for s in ("hiddenfirst","hiddensecond","wrongold","notchanged","cancelthis"))
                class RebootCheck(Account):
                    def exercise(self,shot,q,type_text,key):
                        def screen():
                            q("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
                            return vga_text(self.vga.read_bytes())
                        def submit(line):type_text(line);key("ret")
                        submit("logout")
                        wait(lambda:"KOS login:" in screen(),"reboot login",30)
                        submit("accttest")
                        wait(lambda:"Password:" in screen(),"password prompt",30)
                        submit("hiddensecond")
                        wait(lambda:"accttest@kos:" in screen(),"persisted new password authenticated",30)
                with tempfile.TemporaryDirectory(prefix="kos-account-reboot-") as reboot:
                    run(iso,p/"scratch.img",False,Path(reboot),scenario=RebootCheck("text"))
                    assert b"hiddensecond" not in (Path(reboot)/"serial.log").read_bytes()
        print(f"Account admin: PASS ({os.environ.get('KOS_QEMU_CPUS','2')} vCPU, {mode})",flush=True)
