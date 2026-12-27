#!/usr/bin/env python3
"""Real protected scene: reference geometry, presentation, fallback and cleanup."""
import os,re,sys,time,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import run

class Probe:
    def __init__(self,mode):
        self.mode=mode
        self.display="egl-headless" if mode in ("virgl","scanout") else "none"
    def prepare(self,disk,work):
        self.serial=work/"serial.log";self.vga=work/"cells.bin";self.screenshot=work/"scene.ppm"
        elf=subprocess.check_output(["mtype","-i",str(disk),"::/bin/gpuscene.uelf"])
        assert elf[:7]==b"\x7fELF\x01\x01\x01"
        if self.mode=="foreign":
            f=work/"foreign.uelf";f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            subprocess.run(["mcopy","-o","-i",str(disk),str(f),"::/bin/gpuscene.uelf"],check=True)
    def qemu_args(self,_):
        if self.mode=="virgl":return ["-device","virtio-gpu-gl-pci"]
        if self.mode=="scanout":return ["-vga","none","-device","virtio-vga-gl"]
        if self.mode=="display":return ["-device","virtio-gpu-pci"]
        return []
    def exercise(self,shot,qmp,type_text,key):
        def log():
            # The window manager logs this event on a different CPU. Its
            # complete diagnostic can appear inside a guest stdout record.
            # Strip only this exact non-error event from the parsing view;
            # keep the raw serial log and all scene assertions unchanged.
            return self.serial.read_text(errors="replace").replace("UI: window closed\n", "")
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
        if self.mode=="foreign":
            for cmd in ("gpuscene","/bin/gpuscene.uelf"):text_cmd(cmd,"install matching /bin/gpuscene.uelf",False)
            return
        if self.mode=="text":
            text_cmd("gpuscene","needs the graphical desktop")
            switch_account(enter,screen,"user","user");account="user";wait(prompt,"ordinary user")
            text_cmd("/bin/gpuscene.uelf","needs the graphical desktop")
            return
        def gui(line,marker,timeout=45):
            time.sleep(.45);at=len(log());enter(line)
            wait(lambda:marker in log()[at:],line,timeout);return at
        def inventory():
            at=gui("gpuinfo","inventory complete (Ring 3)")
            m=re.search(r"gpuinfo: state=(\S+) contexts=(\d+) resources=(\d+) resource_kib=(\d+)",log()[at:])
            assert m,log()[at:];return m[1],int(m[2]),int(m[3]),int(m[4])
        expected="ready-3d" if self.mode in ("virgl","scanout") else "display-only-or-failed" if self.mode=="display" else "absent"
        before=inventory();assert before[0]==expected,before
        at=gui("/bin/gpuscene.uelf","gpuscene: reference hash=")
        wait(lambda:"drawn=" in log()[at:],"complete reference metrics")
        expect="left=virtual GPU right=CPU" if self.mode in ("virgl","scanout") else "left=CPU right=CPU"
        assert expect in log()[at:],log()[at:]
        ref=re.search(r"reference hash=([0-9a-fA-F]+) drawn=(\d+)/(\d+)",log()[at:])
        assert ref and ref[1].lower()=="4dfcce77" and int(ref[2])==12670 and int(ref[3])==19200,log()[at:]
        print("Reference",ref.groups(),flush=True)
        if self.mode not in ("virgl","scanout"):
            wait(lambda:"reference_copy_wrong=" in log()[at:],"CPU comparison")
            m=re.search(r"unmatched_pixels=(\d+).*reference_copy_wrong=(\d+)",log()[at:])
            assert m and int(m[1])<=int(ref[3])//100 and int(m[2])==0,log()[at:]
        # Freeze the image and verify that both halves really contain
        # differently tinted checkerboard texels, not a blank/black window.
        key("spc");wait(lambda:"gpuscene: paused" in log()[at:],"pause")
        def paired_image():
            width,height,pixels=shot()
            bg=bytes.fromhex("101828");needle=bg*320
            start=0
            while (offset:=pixels.find(needle,start))>=0:
                start=offset+3
                if offset%3:continue
                x=offset//3%width;y=offset//3//width
                if x+320>width or y+120>height:continue
                left=right=0;wrong=0
                for yy in range(y,y+120):
                    row=yy*width*3
                    for xx in range(160):
                        p=row+(x+xx)*3;q=p+160*3
                        a=pixels[p:p+3];b=pixels[q:q+3]
                        left+=a!=bg;right+=b!=bg
                        if any(abs(a[i]-b[i])>3 for i in range(3)):wrong+=1
                if 4800<left<19200 and 4800<right<19200 and wrong<=19200//100:
                    return x,y,left,right,wrong
            return None
        if self.mode=="scanout":
            assert "frames=2" in log()[at:],"direct scanout did not use device-owned frames"
        try:
            image=wait(paired_image,"same visible scene in both halves",45)
            print("Visible left/right comparison:",image,flush=True)
        except RuntimeError as err:
            if self.mode=="scanout" and "no surface" in str(err):
                # egl-headless QMP cannot capture this device-owned scanout.
                # Still validate direct-frame selection, completed frames, CPU
                # reference and resource cleanup. No visual match is claimed.
                print("Direct scanout selected; QMP has no capturable surface",flush=True)
            else:
                qmp("screendump",filename="/tmp/kos-gpuscene-failed-"+self.mode+"-"+os.environ["KOS_QEMU_CPUS"]+".ppm")
                raise
        key("spc");wait(lambda:"gpuscene: resumed" in log()[at:],"resume")
        time.sleep(1.0);key("esc")
        wait(lambda:"gpuscene: closed cleanly" in log()[at:],"escape and clean exit",30)
        m=re.search(r"samples=(\d+).*CPU_draw_us=(\d+) scene_draw_us=(\d+) compose_us=(\d+) present_us=(\d+)",log()[at:])
        assert m and int(m[1])>0 and int(m[2])>0 and int(m[3])>0,log()[at:]
        print("Timing samples, CPU/scene/compose/present us:",m.groups(),flush=True)
        after=inventory()
        assert after[1:]==before[1:],"resources not released"
        print("Resources before/after:",before,after,flush=True)
        # Strict hardware refusal on fallback; timed forced renderer otherwise.
        if self.mode not in ("virgl","scanout"):gui("gpuscene --hardware","gpuscene: no renderer")
        gui("gpuscene "+("--hardware" if self.mode in ("virgl","scanout") else "--software")+" --seconds 2","gpuscene: closed cleanly",45)
        assert inventory()[1:]==before[1:],"timed cleanup failed"

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ((sys.argv[3],) if len(sys.argv)>3 else ("text","foreign","graphics")):
            with tempfile.TemporaryDirectory(prefix="kos-gpu-scene-") as work:
                run(iso,seed,mode not in ("text","foreign"),Path(work),scenario=Probe(mode))
            print(f"GPU scene {mode}: PASS ({cpus} vCPU)",flush=True)
