#!/usr/bin/env python3
"""Verify authenticated, deferred CPU policy requests from the real /bin."""
import os,re,sys,time,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import run

class Probe:
    def __init__(self,mode):self.mode=mode
    def prepare(self,disk,work):
        self.vga=work/"cells.bin";self.serial=work/"serial.log"
        for name in ("cpuquota","cpuadapt"):
            image=subprocess.check_output(["mtype","-i",str(disk),f"::/bin/{name}.uelf"])
            assert image[:7]==b"\x7fELF\x01\x01\x01"
        if self.mode=="foreign":
            foreign=work/"foreign.uelf";foreign.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(foreign),"::/bin/cpuquota.uelf"],check=True)
            return
        for path in ("::/home/users","::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),path],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),path],check=True)
        source=work/"cpuperm.c"
        source.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
int main(void){
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_ADMIN),0,0,0)!=KOS_SC_E_ACCESS)return 1;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_ADMIN),1,0,0)!=KOS_SC_E_ARGUMENT)return 2;
    puts("CPU ADMIN DENIED PASS");return 0;
}
""")
        subprocess.run(["mcopy","-i",str(disk),str(source),"::/home/users/0/cpuperm.c"],check=True)
    def qemu_args(self,_):return []
    def exercise(self,shot,qmp,type_text,key):
        account="root"
        def screen():
            qmp("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            raw=self.vga.read_bytes()[::2]
            return "\n".join(raw[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(raw),80))
        def prompt():return screen().rstrip().splitlines()[-1].startswith(account+"@kos:") and screen().rstrip().endswith(("#","$"))
        def enter(line):type_text(line);key("ret")
        def command(line,marker,serial=True):
            enter("clear");wait(prompt,"clear prompt")
            at=len(self.serial.read_text(errors="replace"));enter(line)
            try:
                wait(lambda:marker in (self.serial.read_text(errors="replace")[at:] if serial else screen()),line,40)
                wait(prompt,"returned prompt")
            except RuntimeError as err:raise RuntimeError(screen()) from err
            return self.serial.read_text(errors="replace")[at:]
        if self.mode=="foreign":
            for name in ("cpuquota","/bin/cpuquota.uelf"):
                command(name+" on","install matching /bin/cpuquota.uelf",False)
            command("cpuadapt","mode=learn")
            return
        if self.mode=="handoff":
            command("cpuadapt observe","result=observe mode=observe")
            command("cpuquota on","result=on enabled=1")
            command("cpuquota sweep 6","result=sweep")
            time.sleep(1)
            command("cpuadapt active rule","result=active mode=rule")
            time.sleep(8)
            command("cpuadapt observe","result=observe mode=observe")
            command("cpuquota","enabled=0 quota_pct=100.0")
            assert "cpuquota-sweep: stopped" in self.serial.read_text(errors="replace")
            return
        if self.mode=="reboot":
            command("cpuadapt observe","result=observe mode=observe")
            command("cpuquota on","result=on enabled=1")
            command("cpuquota -10 60","result=ok enabled=1 quota_pct=90.0")
            at=len(self.serial.read_text(errors="replace"))
            qmp("system_reset")
            time.sleep(2.5)
            for k in ("down","down","ret"):key(k)
            wait(lambda:"Starting text shell" in self.serial.read_text(errors="replace")[at:],"fresh boot",60)
            time.sleep(.7)
            for part in ("root","root"):enter(part)
            wait(prompt,"root prompt after reboot",30)
            # KOs learns again from boot (#475): the rule in charge, at 100%
            command("cpuquota","enabled=1 quota_pct=100.0")
            command("cpuadapt","mode=learn")
            return
        # Learning by default (#475): the rule holds the quota, nobody else may
        command("cpuquota","enabled=1 quota_pct=100.0")
        command("/bin/cpuadapt.uelf","mode=learn")
        command("cpuquota -10 3","result=refused")
        command("cpuadapt active model","result=refused mode=learn")
        command("cpuadapt observe","result=observe mode=observe")
        command("cpuquota","enabled=0 quota_pct=100.0")
        command("cpuadapt log 2","cpuadapt-log:")
        command("cpuquota -7","result=invalid")
        command("cpuquota on extra","result=invalid")
        command("cpuquota on","result=on enabled=1")
        command("cpuquota -10 3","result=ok enabled=1 quota_pct=90.0")
        time.sleep(5)
        command("cpuquota","enabled=1 quota_pct=100.0")
        command("cpuquota off","result=off enabled=0 quota_pct=100.0")
        command("cpuadapt active rule","result=active mode=rule")
        command("cpuadapt learn","result=learn mode=learn")
        command("cpuadapt observe","result=observe mode=observe")
        command("cpuquota","enabled=0 quota_pct=100.0")
        switch_account(enter,screen,"user","user");account="user";wait(prompt,"ordinary user")
        command("cpuquota","enabled=0 quota_pct=100.0")
        command("cpuadapt","mode=observe")
        command("cpuadapt log 1","cpuadapt-log:")
        for cmd in ("cpuquota on","cpuquota -10 60","cpuquota sweep 6",
                    "cpuadapt off","cpuadapt active rule","cpuadapt learn","cpuadapt model file /model.mdl","cpuadapt fault gpu"):
            command(cmd,"denied (root foreground required)",False)
        command("cpuquota","enabled=0 quota_pct=100.0")
        switch_account(enter,screen,"root","root");account="root";wait(prompt,"root session")
        enter("cd /home/users/0");wait(prompt,"private directory")
        command("kcc-user --project -o cpuperm.uelf ./cpuperm.c","cpuperm.uelf (",False)
        command("run-kcc-user /home/users/0/cpuperm.uelf","CPU ADMIN DENIED PASS",False)
        command("cpuquota on","result=on enabled=1")
        command("cpuquota sweep 6","result=sweep")
        time.sleep(1)
        command("cpuquota off","result=off enabled=0 quota_pct=100.0")
        command("cpuquota on","result=on enabled=1 quota_pct=100.0")
        time.sleep(8)
        command("cpuquota","enabled=1 quota_pct=100.0")
        command("cpuquota off","result=off enabled=0 quota_pct=100.0")
        command("cpuadapt off","result=off mode=observe")
        command("cpuadapt on","result=on mode=observe")
        print("Root and ordinary user, lease expiry, sweep cancellation, model refusal and private syscall rejection PASS",flush=True)

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ((sys.argv[3],) if len(sys.argv)>3 else ("normal","foreign","reboot","handoff")):
            with tempfile.TemporaryDirectory(prefix="kos-cpu-admin-") as d:
                run(iso,seed,False,Path(d),scenario=Probe(mode))
            print(f"CPU admin {mode}: PASS ({cpus} vCPU, text)",flush=True)
