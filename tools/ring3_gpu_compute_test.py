#!/usr/bin/env python3
"""Actual installed Ring 3 compute, exact grants, CPU fallback and VirGL."""
import os,re,sys,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import run

class Compute:
    def __init__(self,mode):
        self.mode=mode
        self.display="egl-headless" if mode=="virgl" else "none"

    def prepare(self,disk,work):
        self.work=work
        self.serial=work/"serial.log"
        elf=subprocess.check_output(["mtype","-i",str(disk),"::/bin/gpucompute.uelf"])
        assert elf[:7]==b"\x7fELF\x01\x01\x01" and elf[18:20]==b"\x03\0"
        if self.mode=="foreign":
            f=work/"foreign.uelf";f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(f),"::/bin/gpucompute.uelf"],check=True)
            return
        if self.mode!="none":return
        for path in ("::/home/users","::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),path],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),path],check=True)
        src=work/"denygpu.c"
        src.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
static unsigned req[6]={24,1,8,2,1,17};
static unsigned reply[79];
int main(void) {
    unsigned code=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GPU_COMPUTE);
    if(__builtin_kos_syscall(code,(unsigned)req,sizeof(req),1)!=KOS_SC_E_ACCESS)return 1;
    if(__builtin_kos_syscall(code,(unsigned)reply,sizeof(reply),2)!=KOS_SC_E_ACCESS)return 2;
    puts("GPU COMPUTE FOREIGN DENIED PASS");return 0;
}
""")
        subprocess.run(["mcopy","-i",str(disk),str(src),"::/home/users/0/denygpu.c"],check=True)

    def qemu_args(self,_):
        return ["-device","virtio-gpu-gl-pci"] if self.mode=="virgl" else []

    def exercise(self,shot,q,type_text,key):
        def log():return self.serial.read_text(errors="replace")
        def screen():
            path=self.work/"cells.bin";q("pmemsave",val=0xb8000,size=4000,filename=str(path));cells=path.read_bytes()[::2]
            return "\n".join(cells[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(cells),80)).rstrip()
        account="root"
        def prompt():
            lines=screen().splitlines()
            return lines[-1] if lines and lines[-1].startswith(account+"@kos:") and lines[-1].endswith(("#","$")) else None
        def enter(line):
            p=wait(prompt,"shell prompt")
            # Confirm every input character. Never submit partial or stale commands.
            for i,ch in enumerate(line,1):
                type_text(ch)
                # Blank cells cannot distinguish a trailing space from the
                # unused rest of the line; the next nonspace proves it.
                if ch!=" ":
                    wait(lambda:screen().endswith(p+" "+line[:i]),"echo "+line[:i],5)
            key("ret")
        def command(line,marker,use_serial=True,timeout=40):
            enter("clear");wait(prompt,"clear prompt")
            at=len(log());enter(line)
            wait(lambda:marker in (log()[at:] if use_serial else screen()),line,timeout)
            wait(prompt,"returned prompt",40)
            return log()[at:]
        if self.mode=="foreign":
            for cmd in ("gpucompute","/bin/gpucompute.uelf"):
                command(cmd,"install matching /bin/gpucompute.uelf",False)
            print("gpucompute: replaced ELF denied PASS",flush=True);return
        def inventory():
            out=command("gpuinfo","inventory complete (Ring 3)")
            match=re.search(r"gpuinfo: state=(\S+) contexts=(\d+) resources=(\d+) resource_kib=(\d+)",out)
            assert match,out
            return match[1],int(match[2]),int(match[3]),int(match[4])
        before=inventory()
        expected="ready-3d" if self.mode=="virgl" else "absent"
        assert before[0]==expected,before
        backend="VirGL" if self.mode=="virgl" else "CPU"
        done="gpucompute: done backend="+backend+" closed=1 (Ring 3)"
        for cmd in ("gpucompute","/bin/gpucompute.uelf memory",
                    "gpucompute model","gpucompute posted","gpucompute latency 1"):
            out=command(cmd,done)
            assert "gpucompute: Ring 3" in out and "WRONG" not in out,out
            if self.mode=="virgl" and cmd.endswith(" memory"):assert "intact=2" in out,out
        command("gpucompute --size 4294967295","gpucompute: usage")
        command("gpucompute --runs 5","gpucompute: usage")
        if self.mode=="virgl":
            enter("clear");wait(prompt,"clear prompt")
            at=len(log())
            enter("gpucompute latency 1 --size 64 --layers 3 --runs 4")
            wait(lambda:"gpucompute: Ring 3 mode=5" in log()[at:],"periodic device job started")
            key("ctrl","c")
            wait(lambda:"stopped (Ctrl+C)" in screen(),"compute cancelled",20)
            wait(prompt,"cancelled shell returned")
            command("gpucompute --size 8 --runs 1",done)
        after=inventory()
        assert before==after,(before,after)
        if self.mode=="none":
            enter("cd /home/users/0");wait(prompt,"enter own home")
            command("kcc-user --project -o denygpu.uelf ./denygpu.c","denygpu.uelf (",False,100)
            command("run-kcc-user /home/users/0/denygpu.uelf","GPU COMPUTE FOREIGN DENIED PASS",False)
            switch_account(enter,screen,"user","user");account="user";wait(prompt,"ordinary user")
            command("gpucompute --size 8 --runs 1",done)
        print(f"gpucompute: {self.mode} modes, bounds, permissions and resource cleanup PASS {before} -> {after}",flush=True)

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ("none","virgl","foreign") if cpus==1 else ("none","virgl"):
            with tempfile.TemporaryDirectory(prefix=f"kos-gpucompute-{mode}-") as work:
                run(iso,seed,False,Path(work),scenario=Compute(mode))
