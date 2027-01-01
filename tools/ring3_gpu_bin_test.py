#!/usr/bin/env python3
"""Exercise verified GPU inventory and isolated triangle in real KOs shells."""
import os,re,sys,time,tempfile,subprocess
from pathlib import Path
sys.dont_write_bytecode=True
from account_test_helpers import switch_account
from context_menu_test import wait
from shell_scrollback_test import (run, glyph_text_origin, FG, ROOT_PROMPT, TAB_ACCENT, TAB_WIDTH,
    focused_terminal_input, submit_terminal_command)


_TRIANGLE_CLOSED = re.compile(r"gputri: closed cleanly frames=[0-9]+ \(Ring 3\)")
_WINDOW_CLOSED = "UI: window closed"


def triangle_closed(log):
    """Require the complete success record; tolerate only the observed UI interleave."""
    # A logger on another CPU may append its complete UI notification in
    # the middle of the gputri printf. Keep all other records/line breaks
    # intact; never concatenate arbitrary fragments or accept an unfinished
    # line, a stopped-with-error record or a UI notification alone.
    lines=log.split("\n")
    for i,line in enumerate(lines[:-1]):
        if _TRIANGLE_CLOSED.fullmatch(line):
            return True
        if line.endswith(_WINDOW_CLOSED) and i+1<len(lines)-1:
            prefix=line[:-len(_WINDOW_CLOSED)]
            if prefix and _TRIANGLE_CLOSED.fullmatch(prefix+lines[i+1]):
                return True
    return False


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
        try:
            self._exercise(shot,qmp,type_text,key)
            report=self.serial.read_text(errors="replace")
            # Boot capture and protected gpuinfo must agree on denial. A
            # missing/inaccessible table is not absence of IOMMU hardware.
            assert "IOMMU firmware:" in report and "DMA disabled (not isolation authority)" in report,report
            assert "ACPI definitions:" in report and "AML not executed" in report,report
            assert re.search(r"PCI static roots: (unavailable|unsupported|invalid|ambiguous); roots=0; not authority",report),report
            if self.mode!="foreign":
                peers=re.findall(r"gpuinfo: PCI DMA peers=(incomplete|shared-path|no-shared-path-observed) functions=(\d+) same-slot=(\d+) same-bus=(\d+) common-bridge=(\d+) other-path=(\d+) shared-master=(\d+); ACS unverified; not isolation authority",report)
                assert peers,report
                for state,total,slot,bus,bridge,other,master in peers:
                    total,slot,bus,bridge,other,master=map(int,(total,slot,bus,bridge,other,master))
                    shared=slot+bus+bridge
                    assert total==shared+other and master<=shared and total<128,report
                    assert (state=="incomplete" and total==0 or
                            state=="shared-path" and shared>0 or
                            state=="no-shared-path-observed" and shared==0),report
                units=re.findall(r"gpuinfo: DMA peer units=(unavailable|incomplete|budget-exceeded|compared) target=([a-z-]+) peers=(\d+) same=(\d+) different=(\d+) alias-affected=(\d+) unknown=(\d+); not isolation authority",report)
                assert len(units)==len(peers),report
                for unit, topology in zip(units, peers):
                    state,target,total,same,different,alias,unknown=unit
                    total,same,different,alias,unknown=map(int,(total,same,different,alias,unknown))
                    assert total==sum(map(int,topology[2:5]))==same+different+alias+unknown,report
                    if state=="compared":
                        assert target=="declared" and not alias and not unknown and total<=16,report
                    elif state=="budget-exceeded":
                        assert total>16 and unknown==total,report
                    elif target!="declared":
                        assert unknown==total and not same and not different and not alias,report
                roms=re.findall(r"gpuinfo: PCI type0 ROM assigned=(\d+) enabled=(\d+) unresolved=(\d+) BAR-hit=(\d+); extents unknown; not authority",report)
                assert roms,report
                for assigned,enabled,unknown,hits in roms:
                    assigned,enabled,unknown,hits=map(int,(assigned,enabled,unknown,hits))
                    assert enabled<=assigned<=unknown<=128 and hits<=6*assigned,report
                bridge_resources=re.findall(r"gpuinfo: PCI type1 resources BARs=(\d+) ROMs=(\d+) ROM-enabled=(\d+) unresolved=(\d+) BAR-hit=(\d+) state=(incomplete|bounded); extents unknown; not authority",report)
                assert len(bridge_resources)==len(roms),report
                for bars,rom,enabled,unknown,hits,state in bridge_resources:
                    bars,rom,enabled,unknown,hits=map(int,(bars,rom,enabled,unknown,hits))
                    assert enabled<=rom<=64 and bars<=128 and bars+rom<=unknown<=192 and hits<=6*(bars+rom),report
                assert re.search(r"gpuinfo: boot resource exclusions=(declared|unknown); not authority",report),report
                assert re.search(r"gpuinfo: PCI boot resource cross-check unknown=0 overlap=0; not authority",report),report
                assert re.search(r"gpuinfo: PCI static roots=(unavailable|unsupported|invalid|ambiguous) roots=0; not authority",report),report
                rows=re.findall(r"gpuinfo: PCI root cross-check memory=(\d+) root-unknown=(\d+) extent-unknown=(\d+) denied=(\d+) consistent=(\d+); not authority",report)
                assert rows and all(int(total)==int(unknown) and int(extent)==int(denied)==int(consistent)==0 for total,unknown,extent,denied,consistent in rows),report
                assert re.search(r"gpuinfo: ACPI definitions=[^\n]+ FADT=\d+ DSDT-bytes=\d+ SSDT=\d+; AML not executed",report),report
                assert re.search(r"gpuinfo: IOMMU [^\n]+ DMAR=\d+ IVRS=\d+; native DMA disabled",report),report
                assert re.search(r"gpuinfo: IOMMU requester=[a-z-]+ RMRR=\d+ above4G=\d+; not authority",report),report
                exclusions=re.findall(r"gpuinfo: DMA reservations=(unavailable|unsupported|incomplete|ambiguous|unassigned|shared|declared) records=(\d+) ranges=(\d+); not authority",report)
                assert exclusions and all(int(ranges)<=int(records) and (state=="declared" or int(records)==int(ranges)==0) for state,records,ranges in exclusions),report
                assert re.search(r"gpuinfo: AMD IVRS requester=[a-z-]+ IVMD=\d+ above4G=\d+ aliases-in=\d+; not authority",report),report
                assert re.search(r"gpuinfo: PCI MCFG=[^\n]+ allocations=\d+ RAM-overlap=\d+ unknown=\d+; ECAM not mapped",report),report
                assert re.search(r"gpuinfo: segment0 ECAM bus=[a-zA-Z0-9-]+ BAR-page-overlap=\d+ EA-extent-overlap=\d+; not authority",report),report
        except RuntimeError:
            if self.mode not in ("text","foreign"):
                evidence = Path(os.environ.get("KOS_CI_EVIDENCE_DIR", str(self.serial.parent)))
                evidence.mkdir(parents=True, exist_ok=True)
                qmp("screendump", filename=str(evidence / f"kos-gpu-bin-{self.mode}-{os.environ.get('KOS_QEMU_CPUS','2')}cpu-failed.ppm"))
            raise

    def _exercise(self,shot,qmp,type_text,key):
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
            report=text_cmd("/bin/gpuinfo.uelf","inventory complete (Ring 3)")
            assert re.search(r"PCI display inventory: [1-9]\d* device", report),report
            assert "native MMIO/DMA not initialized" in report and "extents unknown" in report,report
            assert re.search(r"gpuinfo: PCI EA=(absent|empty|declared|malformed) caps=\d+ entries=\d+ BAR0=\S+ candidates=\d+ RAM-overlap=\d+ unknown=\d+; not authority",report),report
            assert re.search(r"gpuinfo: PCI BAR conflicts peers=[1-9]\d* pairs=\d+ same-page=\d+ EA-hit=\d+ unknown=\d+ other-headers=\d+ type0=(bounded|incomplete); not authority",report),report
            assert "gfx3d probe=1x1 auto=CPU software=CPU hardware=unavailable" in report,report
            assert "gfx3d auto reason=no 3D device" in report,report
            assert "PMM: firmware memory map accepted" in log(),log()
            assert "firmware RAM map available; not BAR extent authority" in report,report
            text_cmd("gputri","needs the graphical desktop")
            text_cmd("gpucompute","gpucompute: done backend=CPU closed=1 (Ring 3)")
            text_cmd("gpucompute --size 999","gpucompute: usage")
            switch_account(enter,screen,"user","user");account="user";wait(prompt,"ordinary user")
            text_cmd("gpuinfo","gpuinfo: state=absent")
            text_cmd("/bin/gputri.uelf","needs the graphical desktop")
            text_cmd("/bin/gpucompute.uelf","gpucompute: done backend=CPU closed=1 (Ring 3)")
            return
        # A created shell thread is not yet a focused terminal. Track the
        # exact active tab/prompt and verify each character before Enter.
        def park_pointer():
            qmp("input-send-event", events=[
                {"type":"abs","data":{"axis":"x","value":0}},
                {"type":"abs","data":{"axis":"y","value":0}},
            ])
        park_pointer()
        def find_first_tab():
            frame=shot()
            w,_,rgb=frame
            needle=TAB_ACCENT*(TAB_WIDTH-1)
            offset=rgb.find(needle)
            while offset>=0:
                if offset%3==0:
                    pos=(offset//3%w,offset//3//w)
                    if focused_terminal_input(frame,pos,0,""):
                        return pos
                offset=rgb.find(needle,offset+1)
            return None
        first=wait(find_first_tab,"focused first GPU terminal")
        tab=0
        prompt_text=ROOT_PROMPT
        path_cols=()
        def ready():
            return focused_terminal_input(shot(),first,tab,"",prompt=prompt_text,
                                          path_cols=path_cols)
        def gui_cmd(line,marker=None,timeout=40):
            nonlocal prompt_text,path_cols
            at=len(log())
            submit_terminal_command(shot,type_text,key,first,tab,line,
                                    prompt=prompt_text,path_cols=path_cols)
            if line=="cd /home/users/0":
                prompt_text="root@kos:~# ";path_cols=(9,)
                wait(ready,"GPU terminal home prompt")
            elif line=="cd /home/examples":
                prompt_text="root@kos:/home/examples# "
                path_cols=tuple(range(len("root@kos:/home/"),len("root@kos:/home/examples")))
                wait(ready,"GPU terminal examples prompt")
            if marker:wait(lambda:marker(log()[at:]) if callable(marker) else marker in log()[at:],line,timeout)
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
            # Do not let the mouse sprite obscure exact glyph/cursor checks.
            park_pointer()
        def inventory():
            off=gui_cmd("gpuinfo","inventory complete (Ring 3)")
            m=re.search(r"gpuinfo: state=(\S+) contexts=(\d+) resources=(\d+) resource_kib=(\d+)",log()[off:])
            assert m,log()[off:]
            assert re.search(r"PCI display inventory: [1-9]\d* device", log()[off:]),log()[off:]
            report=log()[off:]
            assert "native MMIO/DMA not initialized" in report,report
            assert re.search(r"gpuinfo: PCI EA=(absent|empty|declared|malformed) caps=\d+ entries=\d+ BAR0=\S+ candidates=\d+ RAM-overlap=\d+ unknown=\d+; not authority",report),report
            assert re.search(r"gpuinfo: PCI BAR conflicts peers=[1-9]\d* pairs=\d+ same-page=\d+ EA-hit=\d+ unknown=\d+ other-headers=\d+ type0=(bounded|incomplete); not authority",report),report
            expected_modes=("auto=VirGL software=CPU hardware=VirGL" if self.mode=="virgl"
                            else "auto=CPU software=CPU hardware=unavailable")
            assert "gfx3d probe=1x1 "+expected_modes in report,report
            reason=("3D device ready" if self.mode=="virgl" else
                    "device only displays (no 3D)" if self.mode=="display" else "no 3D device")
            assert "gfx3d auto reason="+reason in report,report
            assert "PMM: firmware memory map accepted" in log(),log()
            assert "firmware RAM map available; not BAR extent authority" in report,report
            wait(ready,"GPU inventory prompt returned")
            return m[1],int(m[2]),int(m[3]),int(m[4])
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
        tx,ty=first
        shells=log().count("Threaded shell created")
        click(tx+126,ty-10)
        wait(lambda:log().count("Threaded shell created")>shells,"second terminal tab")
        # Select the actual second tab after it exists and put keyboard focus
        # on its client. The first tab is intentionally still waiting on gputri.
        tab=1;prompt_text=ROOT_PROMPT;path_cols=()
        click(tx+TAB_WIDTH+16,ty-10)
        click(tx+30,ty+20)
        wait(ready,"focused second GPU terminal")
        gui_cmd(f"run-kcc-user /home/users/0/gpucheck.uelf {owner}")
        wait(lambda:glyph_text_origin(shot(),"PU FOREIGN DENIED PASS",FG),"private ELF denied both inventory and foreign window",45)
        assert color("36c8f2"),"other process changed the first triangle"
        during=inventory()
        if self.mode=="virgl":assert during[1]>before[1] and during[2]>before[2],(before,during)
        gui_cmd("gputri "+("--hardware" if self.mode=="virgl" else "--software")+" --seconds 3",triangle_closed,45)
        assert color("36c8f2"),"first triangle disappeared when second exited"
        px,py=wait(lambda:color("36c8f2"),"first triangle")
        click(px+5,py+1);at=len(log());key("esc")
        wait(lambda:triangle_closed(log()[at:]),"first triangle closed")
        wait(lambda:not color("36c8f2"),"clean window removal")
        # Return to second tab (or click the terminal) before collecting resources.
        click(tx+TAB_WIDTH+16,ty-10)
        click(tx+30,ty+20)
        wait(ready,"second GPU terminal after first window closes")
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
