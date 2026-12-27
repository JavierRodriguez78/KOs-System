#!/usr/bin/env python3
"""Real text shell: protected model command, policy and memory cleanup."""
import os,re,sys,time,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import run
from cpu_model_file_test import files

class Probe:
    def __init__(self,mode): self.mode=mode
    def prepare(self,disk,work):
        self.vga=work/"cells.bin";self.serial=work/"serial.log"
        image=subprocess.check_output(["mtype","-i",str(disk),"::/bin/cpumodel.uelf"])
        assert image[:7]==b"\x7fELF\x01\x01\x01"
        if self.mode=="foreign":
            foreign=work/"foreign.uelf"
            foreign.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(foreign),"::/bin/cpumodel.uelf"],check=True)
        else:
            model=work/"m685.mdl";model.write_bytes(files()["m685.mdl"][0])
            subprocess.run(["mcopy","-i",str(disk),str(model),"::/"],check=True)
    def qemu_args(self,_): return []
    def exercise(self,shot,qmp,type_text,key):
        account="root"
        def screen():
            qmp("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            raw=self.vga.read_bytes()[::2]
            return "\n".join(raw[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(raw),80))
        def prompt():return screen().rstrip().splitlines()[-1].startswith(account+"@kos:") and screen().rstrip().endswith(("#","$"))
        def enter(line):type_text(line);key("ret")
        def command(line,marker,serial=False):
            enter("clear");wait(prompt,"clear prompt")
            at=len(self.serial.read_text(errors="replace"))
            enter(line)
            try:
                wait(lambda:marker in (self.serial.read_text(errors="replace")[at:] if serial else screen()),line,40)
                wait(prompt,"returned prompt")
            except RuntimeError as err:raise RuntimeError(screen()) from err
        if self.mode=="foreign":
            for name in ("cpumodel","/bin/cpumodel.uelf"):
                command(name,"install matching /bin/cpumodel.uelf")
            return
        def memory():
            command("free","Physical frames:")
            m=re.search(r"Physical frames: (\d+) total, (\d+) used, (\d+) free",screen())
            assert m,screen();return int(m[3])
        def quota():
            off=len(self.serial.read_text(errors="replace"))
            command("cpustat","cpustat: seq=",True)
            m=re.search(r" quota=([\d.]+)",self.serial.read_text(errors="replace")[off:])
            assert m,screen();return m.group(1)
        # Warm the filesystem and telemetry caches before measuring process reaping.
        command("cpumodel file /m685.mdl","status=ok shape=6-8-5 params=101",True)
        q0=quota();before=memory()
        command("cpumodel","no change proposed",True)
        command("/bin/cpumodel.uelf test","cpumodel: test checks=283 failed=0",True)
        command("cpumodel test extra","Usage: cpumodel",True)
        command("cpumodel file /m685.mdl","status=ok shape=6-8-5 params=101",True)
        time.sleep(2);after=memory()
        assert after>=before-4,(before,after)
        # Original internal file command bypassed normal permissions; this one cannot.
        switch_account(enter,screen,"user","user");account="user";wait(prompt,"ordinary user")
        command("cpumodel file /m685.mdl","status=read-error",True)
        command("cpumodel","no change proposed",True)
        time.sleep(2);ubefore=memory()
        command("cpumodel test","cpumodel: test checks=283 failed=0",True)
        time.sleep(2);uafter=memory()
        assert uafter>=ubefore-4,(ubefore,uafter)
        assert quota()==q0
        print(f"Memory root {before}/{after}, user {ubefore}/{uafter} frames; quota unchanged",flush=True)

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ("normal","foreign"):
            with tempfile.TemporaryDirectory(prefix="kos-cpumodel-") as d:
                run(iso,seed,False,Path(d),scenario=Probe(mode))
            print(f"CPU model {mode}: PASS ({cpus} vCPU, text)",flush=True)
