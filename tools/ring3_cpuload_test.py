#!/usr/bin/env python3
"""Exercise bounded isolated CPU load via both real shell entry points."""
import os,re,sys,time,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import FG,glyph_text_origin,run
from ring3_net_gui_tabs import ProgressTabs

class Probe:
    def __init__(self,mode,graphical=False):
        self.mode,self.graphical=mode,graphical
    def prepare(self,disk,work):
        self.vga=work/"cells.bin"; self.serial=work/"serial.log"
        image=subprocess.check_output(["mtype","-i",str(disk),"::/bin/cpuload.uelf"])
        assert image[:7]==b"\x7fELF\x01\x01\x01"
        if self.mode=="missing":
            subprocess.run(["mdel","-i",str(disk),"::/bin/cpuload.uelf"],check=True)
        elif self.mode=="foreign":
            foreign=work/"foreign.uelf"; foreign.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(foreign),"::/bin/cpuload.uelf"],check=True)
        elif not self.graphical:
            for path in ("::/home/users","::/home/users/0"):
                if subprocess.run(["mdir","-i",str(disk),path],capture_output=True).returncode:
                    subprocess.run(["mmd","-i",str(disk),path],check=True)
            source=work/"loadcheck.c"
            source.write_text(r'''#include <stdio.h>
#include <kos/user_syscall.h>
int main(void) {
    if (__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_LOAD_STEP),1,0,0)!=KOS_SC_E_ACCESS) return 1;
    puts("LOAD DENIED PASS"); return 0;
}
''')
            subprocess.run(["mcopy","-i",str(disk),str(source),"::/home/users/0/loadcheck.c"],check=True)
    def qemu_args(self,_): return []
    def exercise(self,shot,qmp,type_text,key):
        cpus=int(os.environ["KOS_QEMU_CPUS"])
        def screen():
            qmp("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            raw=self.vga.read_bytes()[::2]
            return "\n".join(raw[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(raw),80))
        def visible(text):
            if not self.graphical:return text in screen()
            f=shot();return glyph_text_origin(f,text,FG) or (len(text)>5 and glyph_text_origin(f,text[1:],FG))
        account="root"
        def prompt():return screen().rstrip().splitlines()[-1].startswith(account+"@kos:") and screen().rstrip().endswith(("#","$"))
        def enter(line):type_text(line);key("ret")
        def cmd(line,marker,seconds=25):
            enter("clear");wait(lambda:not visible(marker),"fresh screen")
            if not self.graphical:wait(prompt,"fresh prompt")
            else:time.sleep(.35)
            type_text(line)
            if self.graphical: wait(lambda:visible(line),"complete command echo",5)
            key("ret")
            try:
                wait(lambda:visible(marker),f"{line}: {marker}",seconds)
                if not self.graphical:wait(prompt,"prompt returned")
            except RuntimeError as err:
                if self.graphical:qmp("screendump",filename=f"/tmp/kos-cpuload-failed-{cpus}.ppm");raise
                raise RuntimeError(screen()) from err
            time.sleep(.4)
        if self.mode in ("missing","foreign"):
            for name in ("cpuload","/bin/cpuload.uelf"):
                cmd(name+" 1 5","install matching /bin/cpuload.uelf")
            cmd("ps","Own Ring 3 processes | UID 0 | count 1");return
        if self.mode=="bounds":
            cmd("cpuload 16 90","16 background threads for 90 s")
            cmd("cpuload 1 5","worker limit or resources unavailable")
            cmd("ps","Own Ring 3 processes | UID 0 | count 17")
            cmd("cpuload stop","stopped 16 Ring 3 workers")
            time.sleep(1.3);cmd("ps","Own Ring 3 processes | UID 0 | count 1")
            cmd("cpuload 1 20 fg","1 foreground threads for 20 s")
            cmd("ps","Own Ring 3 processes | UID 0 | count 2")
            match=re.search(r"^(2\d{9}) 0 .* cpuload$",screen(),re.M);assert match,screen()
            cmd("suspend "+match[1],"suspend: request accepted")
            cmd("ps","Own Ring 3 processes | UID 0 | count 2")
            assert re.search(r"^"+match[1]+r" 0 .* (?:stopped|suspended) .* cpuload$",screen(),re.M),screen()
            time.sleep(22);cmd("ps","Own Ring 3 processes | UID 0 | count 1")
            return
        if not self.graphical:
            cmd("cpuload 17 10","Usage: cpuload")
            cmd("cpuload 1 3601","Usage: cpuload")
            cmd("cpuload 1 20 601","Usage: cpuload")
            cmd("cpuload 1 20 fg extra","Usage: cpuload")
            enter("cd /home/users/0");wait(prompt,"project CWD")
            cmd("kcc-user --project -o loadcheck.uelf ./loadcheck.c","loadcheck.uelf (",60)
            cmd("run-kcc-user /home/users/0/loadcheck.uelf","LOAD DENIED PASS")
            def memory():
                cmd("free","Physical frames:")
                m=re.search(r"Physical frames: (\d+) total, (\d+) used, (\d+) free",screen());assert m,screen();return int(m[3])
            def count(n,uid=0):cmd("ps",f"Own Ring 3 processes | UID {uid} | count {n}")
            count(1);before=memory()
            cmd(f"/bin/cpuload.uelf {cpus} 90",f"cpuload: {cpus} background threads for 90 s")
            # One worker per CPU. They may move between CPUs (#324): `ps`
            # itself runs on CPU 0 and can catch one in the middle of a move
            for attempt in range(3):
                count(cpus+1)
                rows=re.findall(r"^2\d{9} 0 (\d+) (?:ready|running|waiting|sleeping) (\d+) cpuload$",screen(),re.M)
                assert len(rows)==cpus and all(int(c)<cpus for c,_ in rows),screen()
                if {int(c) for c,_ in rows}==set(range(cpus)):break
                time.sleep(1)
            else:raise AssertionError(screen())
            during=memory();assert during<before,(before,during)
            time.sleep(2);offset=len(self.serial.read_text(errors="replace"))
            cmd("cpustat 1","cpustat:")
            rows=self.serial.read_text(errors="replace")[offset:];assert re.search(r"bg_units=[1-9]\d*",rows),rows
            cmd("cpuload stop",f"stopped {cpus} Ring 3 workers")
            time.sleep(1.3);count(1);after=memory();assert after>=before-4,(before,during,after)
            cmd("cpuload 1 100 fg","1 foreground threads for 100 s");count(2)
            switch_account(enter,screen,"user","user");account="user";wait(prompt,"standard session")
            count(1,1001);cmd("cpuload stop","stopped 0 Ring 3 workers")
            cmd("cpuload 1 60 1","1 background threads for 60 s");count(2,1001)
            cmd("cpuload stop","stopped 1 Ring 3 workers");time.sleep(1.3);count(1,1001)
            switch_account(enter,screen,"root","root");account="root";wait(prompt,"root session");count(2)
            cmd("cpuload stop","stopped 1 Ring 3 workers");time.sleep(1.3);count(1)
            cmd("cpuload 1 5 1","1 background threads for 5 s");count(2)
            time.sleep(6.5);count(1);print(f"Memory frames before/during/after: {before}/{during}/{after}",flush=True)
        else:
            tabs=ProgressTabs(shot,qmp,type_text,key);tabs.prepare_second()
            cmd(f"cpuload {cpus} 60",f"cpuload: {cpus} background threads for 60 s")
            tabs.select(1,prompt=True);cmd("free","memory (KiB):")
            cmd("ps",f"Own Ring 3 processes | UID 0 | count {cpus+1}")
            cmd("cpuload stop",f"stopped {cpus} Ring 3 workers");time.sleep(1.3)
            cmd("ps","Own Ring 3 processes | UID 0 | count 1")
            tabs.select(0,prompt=True);cmd("echo responsive","responsive")

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        modes=(("normal",False),("normal",True),("missing",False),("foreign",False))
        if cpus==4: modes+=(("bounds",False),)
        for mode,gui in modes:
            with tempfile.TemporaryDirectory(prefix="kos-cpuload-") as d:
                run(iso,seed,gui,Path(d),scenario=Probe(mode,gui))
            print(f"CPU load {mode}: PASS ({cpus} vCPU, {'GUI' if gui else 'text'})",flush=True)
