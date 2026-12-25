#!/usr/bin/env python3
"""Exercise verified GPU inventory and isolated triangle in real KOs shells."""
import os,re,sys,time,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from context_menu_test import wait
from shell_scrollback_test import run,glyph_text_origin,FG,submit_terminal_command


def compute_gui(shot,type_text,key,log,first):
    for cmd in ("gpucompute","gpucompute memory","gpucompute model","gpucompute posted"):
        at=len(log())
        submit_terminal_command(shot,type_text,key,first,0,cmd)
        wait(lambda:"gpucompute: done backend=VirGL closed=1 (Ring 3)" in log()[at:],cmd,40)


class Probe:
    def __init__(self,mode):
        self.mode=mode
        self.display="egl-headless" if mode=="virgl" else "none"
    def prepare(self,disk,work):
        self.serial=work/"serial.log";self.vga=work/"cells.bin"
        for name in ("gpuinfo","gputri","gpucompute"):
            elf=subprocess.check_output(["mtype","-i",str(disk),f"::/bin/{name}.uelf"])
            assert elf[:7]==b"\x7fELF\x01\x01\x01"
        if self.mode=="foreign":
            f=work/"foreign.uelf";f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            for name in ("gpuinfo","gputri","gpucompute"):
                subprocess.run(["mcopy","-o","-i",str(disk),str(f),f"::/bin/{name}.uelf"],check=True)
            return
        if self.mode=="text":return
        for path in ("::/home/users","::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),path],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),path],check=True)
        src=work/"gpucheck.c"
        src.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
#include <kos/gfx.h>
static unsigned char report[3704];
static unsigned int pixels[240*180];
int main(int argc,char** argv) {
    unsigned code=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GPU_REPORT);
    if(__builtin_kos_syscall(code,(unsigned)report,sizeof(report),0)!=KOS_SC_E_ACCESS)return 1;
    unsigned compute[6]={24,1,8,2,1,17};
    unsigned result[79];
    code=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GPU_COMPUTE);
    if(__builtin_kos_syscall(code,(unsigned)compute,sizeof(compute),1)!=KOS_SC_E_ACCESS)return 7;
    if(__builtin_kos_syscall(code,(unsigned)result,sizeof(result),2)!=KOS_SC_E_ACCESS)return 8;
    if(argc!=2)return 2;
    unsigned h=0;char* p=argv[1];while(*p>='0'&&*p<='9'){h=h*10+(*p-'0');p++;}
    if(!h||*p)return 3;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GFX_CLOSE),h,0,0)!=KOS_SC_E_HANDLE)return 4;
    kos_gfx_event_t ev;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GFX_EVENT),h,(unsigned)&ev,sizeof(ev))!=KOS_SC_E_HANDLE)return 5;
    kos_gfx_surface_t sf;
    sf.struct_size=sizeof(sf);sf.format=KOS_GFX_FORMAT_XRGB8888;
    sf.width=240;sf.height=180;sf.stride=240*4;sf.length=sizeof(pixels);sf.pixels=pixels;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GFX_PRESENT),h,(unsigned)&sf,sizeof(sf))!=KOS_SC_E_HANDLE)return 6;
    puts("GPU FOREIGN DENIED PASS");return 0;
}
""")
        subprocess.run(["mcopy","-i",str(disk),str(src),"::/home/users/0/gpucheck.c"],check=True)
    def qemu_args(self,_):
        if self.mode=="virgl":return ["-device","virtio-gpu-gl-pci"]
        if self.mode=="display":return ["-device","virtio-gpu-pci"]
        return []
    def exercise(self,shot,qmp,type_text,key):
        def log():return self.serial.read_text(errors="replace")
        def enter(line):type_text(line);key("ret")
        def screen():
            qmp("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            raw=self.vga.read_bytes()[::2]
            return "\n".join(raw[i:i+80].decode("ascii","replace").rstrip() for i in range(0,len(raw),80))
        account="root"
        def prompt():return screen().rstrip().splitlines()[-1].startswith(account+"@kos:") and screen().rstrip().endswith(("#","$"))
        def text_cmd(line,marker,serial=True):
            enter("clear");wait(prompt,"clear prompt")
            at=len(log());enter(line)
            wait(lambda:marker in (log()[at:] if serial else screen()),line,40)
            wait(prompt,"returned prompt")
            return log()[at:]
        if self.mode=="foreign":
            for name in ("gpuinfo","gputri","gpucompute"):
                for cmd in (name,f"/bin/{name}.uelf"):
                    text_cmd(cmd,"install matching /bin/"+name+".uelf",False)
            return
        if self.mode=="text":
            text_cmd("gpuinfo","gpuinfo: state=absent contexts=0 resources=0")
            text_cmd("/bin/gpuinfo.uelf","inventory complete (Ring 3)")
            text_cmd("gputri","needs the graphical desktop")
            text_cmd("gpucompute","gpucompute: done backend=CPU closed=1 (Ring 3)")
            text_cmd("gpucompute --size 999","gpucompute: usage")
            enter("su user user");account="user";wait(prompt,"ordinary user")
            text_cmd("gpuinfo","gpuinfo: state=absent")
            text_cmd("/bin/gputri.uelf","needs the graphical desktop")
            text_cmd("/bin/gpucompute.uelf","gpucompute: done backend=CPU closed=1 (Ring 3)")
            return
        def gui_cmd(line,marker=None,timeout=40):
            time.sleep(.4);at=len(log());enter(line)
            if marker:wait(lambda:marker in log()[at:],line,timeout)
            return at
        def color(rgb,count=10):
            w,_,p=shot();needle=bytes.fromhex(rgb)*count;at=p.find(needle)
            while at>=0:
                if at%3==0:return at//3%w,at//3//w
                at=p.find(needle,at+1)
            return None
        def click(x,y):
            w,h,_=shot()
            qmp("input-send-event",events=[{"type":"abs","data":{"axis":"x","value":round(x*32767/(w-1))}},{"type":"abs","data":{"axis":"y","value":round(y*32767/(h-1))}}])
            time.sleep(.15)
            for down in (True,False):
                qmp("input-send-event",events=[{"type":"btn","data":{"button":"left","down":down}}]);time.sleep(.18)
        def inventory():
            off=gui_cmd("gpuinfo","inventory complete (Ring 3)")
            m=re.search(r"gpuinfo: state=(\S+) contexts=(\d+) resources=(\d+) resource_kib=(\d+)",log()[off:])
            assert m,log()[off:];return m[1],int(m[2]),int(m[3]),int(m[4])
        if self.mode=="kcc":
            gui_cmd("cd /home/examples")
            gui_cmd("kcc-user --project -o /home/users/0/cubo.uelf ./cubo.c")
            wait(lambda:glyph_text_origin(shot(),"cubo.uelf (",FG),"compile old C 3D example with shared adapter",110)
            gui_cmd("run-kcc-user /home/users/0/cubo.uelf")
            wait(lambda:color("f0f0e6",5),"KCC textured cube renders",45)
            key("esc")
            wait(lambda:glyph_text_origin(shot(),"fotogramas en",FG),"KCC cube closes",30)
            return
        expected="ready-3d" if self.mode=="virgl" else "display-only-or-failed" if self.mode=="display" else "absent"
        before=inventory();assert before[0]==expected,before
        if self.mode=="virgl":
            first=wait(lambda:color("5eead4",115),"focused first tab")
            compute_gui(shot,type_text,key,log,first)
            assert inventory()==before,"compute resources left after closure"
        gui_cmd("cd /home/users/0")
        gui_cmd("kcc-user --project -o gpucheck.uelf ./gpucheck.c")
        wait(lambda:glyph_text_origin(shot(),"gpucheck.uelf (",FG),"compile GPU permission probe",90)
        off=gui_cmd("/bin/gputri.uelf","gputri: window=")
        owner=int(re.search(r"gputri: window=(\d+)",log()[off:])[1])
        assert ("renderer virtual 3D device" if self.mode=="virgl" else "renderer CPU") in log()[off:],log()[off:]
        wait(lambda:color("36c8f2"),"triangle actually drawn",45)
        key("spc");wait(lambda:not color("36c8f2"),"triangle hides")
        key("spc");wait(lambda:color("36c8f2"),"triangle returns")
        tx,ty=wait(lambda:color("5eead4",115),"terminal tab bar")
        shells=log().count("Threaded shell created")
        click(tx+126,ty-10)
        wait(lambda:log().count("Threaded shell created")>shells,"second terminal tab")
        time.sleep(.6)
        gui_cmd(f"run-kcc-user /home/users/0/gpucheck.uelf {owner}")
        wait(lambda:glyph_text_origin(shot(),"PU FOREIGN DENIED PASS",FG),"private ELF denied both inventory and foreign window",45)
        assert color("36c8f2"),"other process changed the first triangle"
        during=inventory()
        if self.mode=="virgl":assert during[1]>before[1] and during[2]>before[2],(before,during)
        gui_cmd("gputri "+("--hardware" if self.mode=="virgl" else "--software")+" --seconds 3","gputri: closed cleanly",45)
        assert color("36c8f2"),"first triangle disappeared when second exited"
        px,py=wait(lambda:color("36c8f2"),"first triangle")
        click(px+5,py+1);at=len(log());key("esc")
        wait(lambda:"gputri: closed cleanly" in log()[at:],"first triangle closed")
        wait(lambda:not color("36c8f2"),"clean window removal")
        # Return to second tab (or click the terminal) before collecting resources.
        tx,ty=wait(lambda:color("5eead4",115),"active terminal")
        click(tx+20,ty-10)
        after=inventory()
        assert after[1:]==before[1:],(before,during,after)
        if self.mode!="virgl":gui_cmd("gputri --hardware","gputri: no renderer")
        print(f"GPU windows, foreign requests and cleanup: {before} -> {during} -> {after}",flush=True)

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ((sys.argv[3],) if len(sys.argv)>3 else ("text","foreign","graphics")):
            with tempfile.TemporaryDirectory(prefix="kos-gpu-bin-") as work:
                run(iso,seed,mode not in ("text","foreign"),Path(work),scenario=Probe(mode))
            print(f"GPU bin {mode}: PASS ({cpus} vCPU)",flush=True)
