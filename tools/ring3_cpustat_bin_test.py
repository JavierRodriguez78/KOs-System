#!/usr/bin/env python3
"""Exercise bounded telemetry history, per-CPU coherence and stream cancellation."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from account_test_helpers import switch_account
from context_menu_test import wait
from ring3_net_gui_tabs import ProgressTabs
from shell_scrollback_test import FG, glyph_text_origin, run

ABI_SOURCE = r"""#include <stdio.h>
#include <kos/cpu_sample.h>
int main(int argc, char **argv) {
    kos_cpu_sample_t s;
    uint32_t op=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_SAMPLE);
    uint32_t record=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_RECORD);
    if(sizeof(s)!=440 || argc!=2) return 80;
    s.size=123;
    if(__builtin_kos_syscall(op,(uint32_t)&s,439,0)!=KOS_SC_E_ARGUMENT || s.size!=123) return 81;
    if(__builtin_kos_syscall(op,0x00100000u,440,0)!=KOS_SC_E_ADDRESS) return 82;
    if(kos_user_cpu_sample(&s,0xffffffffu)!=KOS_SC_E_NOT_FOUND) return 83;
    if(kos_user_cpu_sample(&s,0)!=KOS_SC_OK || !s.seq || s.size!=440 || s.version!=1) return 84;
    if(s.reserved!=0 || s.cpus!=(uint32_t)(argv[1][0]-'0') || (s.valid_mask&~s.online_mask)) return 85;
    if(__builtin_kos_syscall(record,30,0,0)!=KOS_SC_E_ACCESS) return 86;
    if(__builtin_kos_syscall(record,0,0,0)!=KOS_SC_E_ACCESS) return 87;
    puts("CPU ABI READ ONLY PASS");
    return 0;
}
"""

def fields(line):
    return dict(word.split("=",1) for word in line.split() if "=" in word)


def completed_serial_lines(path):
    """The guest can still be writing the final line when the host polls.

    Only LF-terminated records belong to the snapshot. Do not ignore a
    malformed completed record: the existing telemetry assertions must
    still reject it.
    """
    return [line.rstrip(b"\r").decode("utf-8", errors="replace")
            for line in path.read_bytes().split(b"\n")[:-1]]


def snapshot_rows(lines, offset, count, cpus):
    new = lines[offset:]
    aggregates = [fields(line) for line in new if line.startswith("cpustat: seq=")]
    cores = [fields(line) for line in new if line.startswith("cpustat-core: seq=")]
    if len(aggregates) < count or len(cores) < count * cpus:
        return None
    return aggregates, cores

class Probe:
    def __init__(self, mode, graphical=False):
        self.mode = mode
        self.graphical = graphical

    def prepare(self, disk, work):
        self.vga = work/"cells.bin"
        self.serial = work/"serial.log"
        image = subprocess.check_output(["mtype","-i",str(disk),"::/bin/cpustat.uelf"])
        assert image[:7]==b"\x7fELF\x01\x01\x01"
        if self.mode=="missing":
            subprocess.run(["mdel","-i",str(disk),"::/bin/cpustat.uelf"],check=True)
        if self.mode=="foreign":
            foreign=work/"foreign.uelf"
            foreign.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/netstats.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(foreign),"::/bin/cpustat.uelf"],check=True)
        if self.mode=="normal" and not self.graphical:
            for folder in ("::/home/users","::/home/users/0"):
                if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                    subprocess.run(["mmd","-i",str(disk),folder],check=True)
            file=work/"cpucheck.c";file.write_text(ABI_SOURCE)
            subprocess.run(["mcopy","-i",str(disk),str(file),"::/home/users/0/cpucheck.c"],check=True)

    def qemu_args(self,_work):return []

    def exercise(self,shot,qmp,type_text,key):
        cpus=int(os.environ["KOS_QEMU_CPUS"])
        def lines():return completed_serial_lines(self.serial)
        def stats():return [fields(l) for l in lines() if l.startswith("cpustat: seq=")]
        def screen():
            qmp("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            data=self.vga.read_bytes()[::2]
            return "\n".join(data[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(data),80))
        def visible(text):
            if not self.graphical:return text in screen()
            frame=shot()
            return glyph_text_origin(frame,text,FG) or (len(text)>5 and glyph_text_origin(frame,text[1:],FG))
        def enter(line):
            type_text(line);key("ret")
        account="root"
        if self.mode=="user":
            switch_account(enter,screen,"user","user");account="user"
            wait(lambda:screen().rstrip().splitlines()[-1].startswith("user@kos:"),"user session")
        def prompt():
            return (screen().rstrip().splitlines()[-1].startswith(account+"@kos:") and
                    screen().rstrip().endswith(("#","$")))
        def fresh(marker):
            enter("clear")
            wait(lambda:not visible(marker),"fresh screen")
            if self.graphical:
                wait(lambda:glyph_text_origin(shot(),"@kos:",FG),"redrawn prompt");time.sleep(.4)
            else:wait(prompt,"redrawn prompt")
        def type_line(line):
            type_text(line)
            if self.graphical:
                try:wait(lambda:glyph_text_origin(shot(),line,FG),"complete input echo",3)
                except RuntimeError:
                    for _ in range(len(line)+1):key("backspace")
                    type_text(line);wait(lambda:glyph_text_origin(shot(),line,FG),"retyped input",5)
        def command(line,marker,seconds=30):
            fresh(marker);type_line(line);key("ret")
            try:
                wait(lambda:visible(marker),f"{line}: {marker}",seconds)
                if not self.graphical:wait(prompt,"prompt returned",20)
            except RuntimeError as err:
                if self.graphical:
                    qmp("screendump",filename=f"/tmp/kos-cpustat-failed-{cpus}.ppm");raise
                raise RuntimeError(screen()) from err
            time.sleep(.35)
        def check_samples(n,line):
            # Use serial transport so long rows are never truncated at 80 columns.
            marker="cpustat-core:"
            fresh(marker)
            offset=len(lines());type_line(line);key("ret")
            def complete():
                return snapshot_rows(lines(), offset, n, cpus)
            aggregates,cores=wait(complete,"complete serial snapshot and every core",40)
            assert len(aggregates)==n,aggregates
            seqs=[int(row["seq"]) for row in aggregates]
            assert seqs==list(range(seqs[0],seqs[0]+n)),seqs
            for row in aggregates:
                assert int(row["cpus"])==cpus
                group=[c for c in cores if c["seq"]==row["seq"]]
                assert {int(c["cpu"]) for c in group}==set(range(cpus))
                assert all(c["state"]=="online" for c in group)
                valid=[c for c in group if "busy" in c]
                assert sum(int(c["busy"])+int(c["idle"]) for c in valid)==int(row["ticks"]),(row,group)
                assert sum(int(c["bg"]) for c in valid)==int(row["bg_ticks"])
                for c in valid:
                    total=int(c["busy"])+int(c["idle"])
                    assert total>0 and abs(float(c["cpu_pct"])*10-round(int(c["busy"])*1000/total))<=1
            if not self.graphical:wait(prompt,"snapshot prompt returned",20)
            time.sleep(.6)

        if self.mode in ("missing","foreign"):
            for name in ("cpustat","/bin/cpustat.uelf","cpustat record 2"):
                command(name,"install matching /bin/cpustat.uelf")
            assert not stats()
            return

        time.sleep(4)
        check_samples(2,"cpustat 2")
        check_samples(1,"/bin/cpustat.uelf 1")
        command("cpustat 0","Usage: cpustat")
        command("cpustat stream 0","Usage: cpustat")
        if self.mode=="user":
            command("cpustat record 2","recorder denied")
            return

        # A finite foreground stream emits distinct sequences and returns.
        offset=len(stats());command("cpustat stream 2","cpustat: stream complete",25)
        seqs=[int(s["seq"]) for s in stats()[offset:]]
        assert len(seqs)>=2 and len(set(seqs))==len(seqs),seqs
        if self.graphical:
            tabs=ProgressTabs(shot,qmp,type_text,key);tabs.prepare_second()
            fresh("cpustat: live stream");type_line("cpustat stream 60");key("ret")
            wait(lambda:visible("cpustat: live stream"),"first tab running")
            tabs.select(1,prompt=True)
            command("free","memory (KiB):")
            key("ctrl","c");time.sleep(.4)
            tabs.select(0)
        else:
            fresh("cpustat: live stream");type_line("cpustat stream 60");key("ret")
            wait(lambda:visible("cpustat: live stream"),"live foreground stream")
        key("ctrl","c")
        wait(lambda:visible("stopped (Ctrl+C)"),"foreground stream cancelled",20)
        if not self.graphical:wait(prompt,"prompt after cancellation",20)
        time.sleep(.6)

        # Explicit root-only passive capture preserves the instrumentation
        # protocol, returns promptly and never emits per-core console rows.
        offset=len(stats());command("cpustat record 5","cpustat-stream: 5 s")
        wait(lambda:len(stats())>=offset+2,"passive serial record",12)
        command("cpustat record 0","cpustat-stream: 0 s")
        time.sleep(.6);stopped=len(stats());time.sleep(2.2);assert len(stats())==stopped
        if not self.graphical:
            enter("cd /home/users/0");time.sleep(.5)
            command("kcc-user --project -o cpucheck.uelf ./cpucheck.c","cpucheck.uelf (",60)
            command("run-kcc-user ./cpucheck.uelf "+str(cpus),"CPU ABI READ ONLY PASS",45)
        command("free","memory (KiB):")

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else (1,4)
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode,gui in (("normal",False),("normal",True),("missing",False),("foreign",False),("user",False)):
            with tempfile.TemporaryDirectory(prefix="kos-cpustat-bin-") as raw:
                run(iso,seed,gui,Path(raw),scenario=Probe(mode,gui))
            print(f"Installed cpustat: PASS ({cpus} vCPU, {mode}, {'GUI' if gui else 'text'})",flush=True)
