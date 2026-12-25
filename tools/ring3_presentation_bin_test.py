#!/usr/bin/env python3
"""Real installed presentation applets, metadata bounds and private windows."""
import os,re,sys,tempfile,subprocess,time
from pathlib import Path
sys.dont_write_bytecode=True
from context_menu_test import wait
from shell_scrollback_test import run, vga_text, glyph_text_origin, FG, submit_terminal_command

NAMES=("gfxinfo","logo","logo32")
class Probe:
    def __init__(self,mode):self.mode=mode
    def prepare(self,disk,work):
        self.serial=work/"serial.log";self.vga=work/"cells.bin"
        for name in NAMES:
            elf=subprocess.check_output(["mtype","-i",str(disk),f"::/bin/{name}.uelf"])
            assert elf[:7]==b"\x7fELF\x01\x01\x01" and elf[16:20]==b"\x02\0\x03\0"
        if self.mode=="foreign":
            f=work/"foreign.uelf";f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            for name in NAMES:
                subprocess.run(["mcopy","-o","-i",str(disk),str(f),f"::/bin/{name}.uelf"],check=True)
        if self.mode!="gui":return
        for path in ("::/home/users","::/home/users/0"):
            if subprocess.run(["mdir","-i",str(disk),path],capture_output=True).returncode:
                subprocess.run(["mmd","-i",str(disk),path],check=True)
        src=work/"p.c"
        src.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
#include <kos/gfx.h>
static unsigned info[5], pixels[320*240];
int main(int argc,char** argv){
    unsigned code=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_DISPLAY_INFO);
    if(__builtin_kos_syscall(code,(unsigned)info,20,0)!=0)return 1;
    if(info[0]!=20||!info[1]||!info[2]||!info[3]||(info[4]!=24&&info[4]!=32))return 2;
    if(__builtin_kos_syscall(code,(unsigned)info,19,0)!=KOS_SC_E_ARGUMENT)return 3;
    if(__builtin_kos_syscall(code,(unsigned)info,20,1)!=KOS_SC_E_ARGUMENT)return 4;
    if(__builtin_kos_syscall(code,0,20,0)!=KOS_SC_E_ADDRESS)return 5;
    kos_gfx_window_desc_t d;d.struct_size=sizeof(d);d.abi_version=KOS_GFX_ABI_VERSION;d.flags=0;d.title[0]=0;
    d.width=321;d.height=240;d.format=KOS_GFX_FORMAT_XRGB8888;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GFX_OPEN),(unsigned)&d,sizeof(d),0)!=KOS_SC_E_ARGUMENT)return 6;
    if(argc!=4)return 7;
    unsigned h=0,w=0,t=0;char* p=argv[1];while(*p>='0'&&*p<='9'){h=h*10+(*p-'0');p++;}
    p=argv[2];while(*p>='0'&&*p<='9'){w=w*10+(*p-'0');p++;}
    p=argv[3];while(*p>='0'&&*p<='9'){t=t*10+(*p-'0');p++;}
    if(!h||!w||!t||w>320||t>240)return 8;
    kos_gfx_surface_t s;s.struct_size=sizeof(s);s.format=KOS_GFX_FORMAT_XRGB8888;
    s.width=w;s.height=t;s.stride=w*4;s.length=w*t*4;s.pixels=pixels;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GFX_PRESENT),h,(unsigned)&s,sizeof(s))!=KOS_SC_E_HANDLE)return 9;
    if(__builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_GFX_CLOSE),h,0,0)!=KOS_SC_E_HANDLE)return 10;
    puts("PRESENTATION ISOLATION PASS");return 0;
}
""")
        subprocess.run(["mcopy","-i",str(disk),str(src),"::/home/users/0/p.c"],check=True)
    def qemu_args(self,_):return []
    def exercise(self,shot,q,type_text,key):
        def log():return self.serial.read_text(errors="replace")
        def enter(line):type_text(line);key("ret")
        def screen():
            q("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        if self.mode!="gui":
            account="root"
            def prompt():
                return screen().rstrip().splitlines()[-1].startswith(account+"@kos:") and screen().rstrip().endswith(("#","$"))
            def cmd(line,marker):
                enter("clear");wait(prompt,"clear prompt",20)
                enter(line);wait(lambda:marker in screen(),line,30);wait(prompt,"returned prompt",20)
                return screen()
            if self.mode=="foreign":
                for name in NAMES:
                    for command in (name,f"/bin/{name}.uelf"):
                        cmd(command,"install matching /bin/"+name+".uelf")
                return
            for name,marker in (("gfxinfo","Framebuffer not available"),("logo","KOs SYSTEM"),("logo32","KOs SYSTEM")):
                for command in (name,f"/bin/{name}.uelf"):
                    out=cmd(command,marker)
                    if name!="gfxinfo":assert "######" in out,out
                    if name=="logo32":assert "graphical desktop unavailable" in out,out
                    assert "addr=0x" not in out
                cmd(name+" invalid","Usage: "+name)
            enter("su user user");account="user";wait(prompt,"ordinary user",30)
            cmd("logo","KOs SYSTEM")
            cmd("gfxinfo","Framebuffer not available")
            return
        def color(rgb,count=10):
            w,_,p=shot();needle=bytes.fromhex(rgb)*count;at=p.find(needle)
            while at>=0:
                if at%3==0:return at//3%w,at//3//w
                at=p.find(needle,at+1)
            return None
        def click(x,y):
            w,h,_=shot()
            q("input-send-event",events=[{"type":"abs","data":{"axis":"x","value":round(x*32767/(w-1))}},{"type":"abs","data":{"axis":"y","value":round(y*32767/(h-1))}}])
            time.sleep(.15)
            for down in (True,False):
                q("input-send-event",events=[{"type":"btn","data":{"button":"left","down":down}}]);time.sleep(.18)
            # Keep the mouse sprite from masking the accent or prompt glyphs.
            q("input-send-event",events=[{"type":"abs","data":{"axis":"x","value":0}},{"type":"abs","data":{"axis":"y","value":0}}])
            time.sleep(.1)
        first=wait(lambda:color("5eead4",115),"first terminal tab")
        def command(line,tab=0,home=False):
            try:
                submit_terminal_command(shot,type_text,key,first,tab,line,
                    **({"prompt":"root@kos:~# ","path_cols":(9,)} if home else {}))
            except RuntimeError:
                w,h,p=shot()
                debug=os.environ.get("KOS_PRESENT_TEST_DEBUG")
                if debug:Path(debug).write_bytes(f"P6\n{w} {h}\n255\n".encode()+p)
                raise
        command("gfxinfo")
        wait(lambda:glyph_text_origin(shot(),"uffer: size=",FG),"public display dimensions")
        command("logo")
        wait(lambda:glyph_text_origin(shot(),"Os SYSTEM",FG),"text logo")
        command("/bin/logo32.uelf")
        wait(lambda:"logo32: private window " in log(),"private window",30)
        h=int(re.search(r"logo32: private window (\d+)",log())[1])
        def art():return color("00ccfb",18)
        pos=wait(art,"original cyan logo pixels",30)
        # Second, distinct shell cannot present or close the first surface.
        tx,ty=first;click(tx+126,ty-10)
        time.sleep(.8)
        debug=os.environ.get("KOS_PRESENT_TEST_DEBUG")
        if debug:
            w,h,p=shot();Path(debug+".tab").write_bytes(f"P6\n{w} {h}\n255\n".encode()+p)
        click(tx+132,ty-10)
        click(tx+30,ty+20)
        time.sleep(.4)
        command("cd /home/users/0",1)
        command("kcc-user --project -o /home/users/0/p.uelf ./p.c",1,home=True)
        wait(lambda:glyph_text_origin(shot(),"p.uelf (",FG),"compile presentation probe",100)
        command("cd /",1,home=True)
        command(f"run-kcc-user /home/users/0/p.uelf {h} 298 223",1)
        wait(lambda:glyph_text_origin(shot(),"RESENTATION ISOLATION PASS",FG),"foreign window and invalid request denied",45)
        pos=art();assert pos,"foreign program destroyed or erased the logo"
        click(pos[0]+5,pos[1]+1);at=len(log());key("esc")
        wait(lambda:"logo32: closed cleanly" in log()[at:],"clean logo close",30)
        wait(lambda:not art(),"logo removed",30)
        click(tx+20,ty-10)
        at=len(log());command("logo32")
        wait(lambda:"logo32: private window " in log()[at:],"reopen after close",30)
        pos=wait(art,"second logo pixels",30)
        # Entire first row of the owned 298px surface is its dark padding.
        # Locate the real compositor titlebar close button above that row.
        x,y=wait(lambda:color("111111",298),"private logo surface background")
        assert x <= pos[0] < x+298 and y <= pos[1] < y+60,(x,y,pos)
        at=len(log());click(x+288,y-10)
        wait(lambda:"logo32: closed cleanly" in log()[at:],"second close via window button",30)
        wait(lambda:not art(),"second window gone",30)

if __name__=="__main__":
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ((sys.argv[3],) if len(sys.argv)>3 else ("text","foreign","gui")):
            with tempfile.TemporaryDirectory(prefix="kos-presentation-") as raw:
                run(iso,seed,mode=="gui",Path(raw),scenario=Probe(mode),legacy=(mode=="legacy"))
            print(f"Presentation bin {mode}: PASS ({cpus} vCPU)",flush=True)
