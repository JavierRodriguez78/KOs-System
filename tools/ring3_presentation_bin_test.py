#!/usr/bin/env python3
"""Real installed presentation applets, metadata bounds and private windows."""
import os,re,sys,tempfile,subprocess,time
from pathlib import Path
sys.dont_write_bytecode=True
from context_menu_test import wait
from shell_scrollback_test import run, vga_text, glyph_text_origin, FG, submit_terminal_command, focused_terminal_input, TextProcessSession

NAMES=("gfxinfo","logo","logo32","gfxinit","gfxclear","cursor","mousedbg","mousespace")

def closed_cleanly(raw_tail, app):
    # The window manager may print this complete diagnostic in the middle
    # of guest stdout on SMP. Remove only that exact non-error event from
    # the fresh post-action slice, leaving the raw serial log unchanged.
    return f"{app}: closed cleanly (Ring 3)\n" in raw_tail.replace("UI: window closed\n", "")

def check_close_log_parser():
    for app in ("logo32","gfxinit","gfxclear"):
        marker=f"{app}: closed cleanly (Ring 3)\n"
        assert closed_cleanly(marker,app)
        for i in range(len(marker)+1):
            assert closed_cleanly(marker[:i]+"UI: window closed\n"+marker[i:],app)
        assert not closed_cleanly("UI: window closed\n",app)
        assert not closed_cleanly(f"{app}: stopped with error\n",app)
        assert not closed_cleanly(f"{app}: closed cleanly",app)
        assert not closed_cleanly(marker[:2]+"unexpected error\n"+marker[2:],app)
class Probe:
    # The graphical checks require a live focused prompt. Do not send an
    # extra Enter while the desktop and shell are still starting.
    skip_boot_enter = True

    def __init__(self,mode):
        self.mode=mode
        if mode=="gui-user":self.graphical_login_keys=("down","tab",*"user","ret")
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
    unsigned cursor=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CURSOR_CONTROL);
    if(__builtin_kos_syscall(cursor,2,0,0)!=KOS_SC_E_ACCESS)return 11;
    if(__builtin_kos_syscall(cursor,3,0,0)!=KOS_SC_E_ARGUMENT)return 12;
    if(__builtin_kos_syscall(cursor,0,0,1)!=KOS_SC_E_ARGUMENT)return 13;
    if(__builtin_kos_syscall(cursor,0,0,0)<=0)return 14;
    unsigned minfo[9];
    unsigned mi=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_MOUSE_INFO);
    unsigned mc=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_MOUSE_CALIBRATE);
    if(__builtin_kos_syscall(mi,(unsigned)minfo,36,0)!=0||minfo[0]!=36||minfo[1]!=1||!(minfo[2]&8))return 15;
    if(__builtin_kos_syscall(mi,(unsigned)minfo,35,0)!=KOS_SC_E_ARGUMENT)return 16;
    if(__builtin_kos_syscall(mi,0,36,0)!=KOS_SC_E_ADDRESS)return 17;
    if(__builtin_kos_syscall(mi,(unsigned)minfo,36,1)!=KOS_SC_E_ARGUMENT)return 18;
    if(__builtin_kos_syscall(mc,2,0,0)!=KOS_SC_E_ACCESS)return 19;
    if(__builtin_kos_syscall(mc,3,1600,1000)!=KOS_SC_E_ACCESS)return 20;
    if(__builtin_kos_syscall(mc,3,0,1000)!=KOS_SC_E_ARGUMENT)return 21;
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
        def screen():
            q("pmemsave",val=0xB8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        if self.mode not in ("gui","gui-user"):
            session=TextProcessSession(screen,type_text,key)
            def cmd(line,marker):
                session.command(line,marker)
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
            for name in ("gfxinit","gfxclear","cursor"):
                for line in (name,f"/bin/{name}.uelf"):
                    cmd(line,"graphical desktop unavailable")
            for line in ("mousedbg","/bin/mousedbg.uelf"):
                out=cmd(line,"Raw byte dumps disabled");assert "Ring 3" in out
                assert "[MD]" not in out
            cmd("mousedbg on","Usage: mousedbg")
            for line in ("mousespace","/bin/mousespace.uelf","mousespace auto"):
                cmd(line,"graphical desktop unavailable")
            cmd("mousespace 4294967296 800 --confirm","Usage: mousespace")
            cmd("gfxclear 1234567","Usage: gfxclear")
            cmd("cursor crosshair","Usage: cursor")
            cmd("gfxinit invalid","Usage: gfxinit")
            session.switch_to_user()
            cmd("logo","KOs SYSTEM")
            cmd("gfxinfo","Framebuffer not available")
            cmd("cursor","graphical desktop unavailable")
            cmd("mousedbg","Raw byte dumps disabled")
            cmd("mousespace auto","graphical desktop unavailable")
            return
        def color(rgb,count=10,frame=None):
            w,_,p=shot() if frame is None else frame
            needle=bytes.fromhex(rgb)*count;at=p.find(needle)
            while at>=0:
                if at%3==0:return at//3%w,at//3//w
                at=p.find(needle,at+1)
            return None
        def click(x,y,park=True):
            w,h,_=shot()
            q("input-send-event",events=[{"type":"abs","data":{"axis":"x","value":round(x*32767/(w-1))}},{"type":"abs","data":{"axis":"y","value":round(y*32767/(h-1))}}])
            time.sleep(.15)
            for down in (True,False):
                q("input-send-event",events=[{"type":"btn","data":{"button":"left","down":down}}]);time.sleep(.18)
            # Keep the mouse sprite from masking prompt glyphs, except in
            # menus whose hover/focus must remain on the clicked control.
            if park:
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
        if self.mode=="gui-user":
            prompt="user@kos:/$ "
            # A tab discovered during desktop startup may move before focus
            # settles. Require the exact ordinary-user prompt, tab and live
            # cursor in the same frame; never issue a command before that.
            def ready():
                frame=shot()
                tab=color("5eead4",115,frame)
                return tab if tab and focused_terminal_input(frame,tab,0,"",prompt=prompt) else None
            try:
                first=wait(ready,"ordinary user login",30)
            except RuntimeError:
                evidence=os.environ.get("KOS_PRESENT_TEST_DEBUG")
                if not evidence and os.environ.get("KOS_CI_EVIDENCE_DIR"):
                    evidence=str(Path(os.environ["KOS_CI_EVIDENCE_DIR"])/f"presentation-gui-user-{os.environ.get('KOS_QEMU_CPUS','unknown')}.ppm")
                if evidence:
                    try:
                        w,h,p=shot()
                        path=Path(evidence)
                        path.parent.mkdir(parents=True,exist_ok=True)
                        path.write_bytes(f"P6\n{w} {h}\n255\n".encode()+p)
                    except OSError as err:
                        print(f"Could not preserve ordinary-user login screenshot: {err}",flush=True)
                raise
            submit_terminal_command(shot,type_text,key,first,0,"cursor crosshair --confirm",prompt=prompt)
            wait(lambda:glyph_text_origin(shot(),"ccess denied",FG),"ordinary user cursor denied",30)
            submit_terminal_command(shot,type_text,key,first,0,"cursor",prompt=prompt)
            wait(lambda:glyph_text_origin(shot(),"ursor style: triangle",FG),"cursor unchanged",30)
            submit_terminal_command(shot,type_text,key,first,0,"mousespace auto",prompt=prompt)
            wait(lambda:glyph_text_origin(shot(),"preview only",FG),"ordinary user auto preview",30)
            submit_terminal_command(shot,type_text,key,first,0,"mousespace auto --confirm",prompt=prompt)
            wait(lambda:glyph_text_origin(shot(),"ousespace: access denied",FG),"ordinary user auto denied",30)
            submit_terminal_command(shot,type_text,key,first,0,"clear",prompt=prompt)
            submit_terminal_command(shot,type_text,key,first,0,"mousespace 1600 1000 --confirm",prompt=prompt)
            wait(lambda:glyph_text_origin(shot(),"ousespace: access denied",FG),"ordinary user manual denied",30)
            submit_terminal_command(shot,type_text,key,first,0,"clear",prompt=prompt)
            submit_terminal_command(shot,type_text,key,first,0,"mousespace",prompt=prompt)
            wait(lambda:glyph_text_origin(shot(),"ouse space: 1280x800",FG),"ordinary session unchanged",30)
            return
        command("cursor")
        wait(lambda:glyph_text_origin(shot(),"ursor style: triangle",FG),"cursor read-only query",30)
        command("cursor crosshair")
        wait(lambda:glyph_text_origin(shot(),"sage: cursor",FG),"explicit confirmation required",30)
        command("cursor crosshair --confirm")
        wait(lambda:glyph_text_origin(shot(),"ursor style set to crosshair",FG),"root confirmed cursor change",30)
        command("/bin/cursor.uelf")
        wait(lambda:glyph_text_origin(shot(),"ursor style: crosshair",FG),"cursor state changed",30)
        command("cursor triangle --confirm")
        wait(lambda:glyph_text_origin(shot(),"ursor style set to triangle",FG),"root restores triangle",30)
        command("mousedbg")
        wait(lambda:glyph_text_origin(shot(),"aw byte dumps disabled",FG),"redacted mouse diagnostic",30)
        command("mousespace 1600 1000 --confirm")
        wait(lambda:glyph_text_origin(shot(),"ouse space: 1600x1000",FG),"root session calibration",30)
        command("clear")
        command("mousespace auto")
        wait(lambda:glyph_text_origin(shot(),"preview only",FG),"auto preview",30)
        assert glyph_text_origin(shot(),"ouse space: 1600x1000",FG),"preview changed calibration"
        command("mousespace 320 200 --confirm")
        wait(lambda:glyph_text_origin(shot(),"invalid dimensions",FG),"scale bound rejected",30)
        command("clear")
        command("mousespace")
        wait(lambda:glyph_text_origin(shot(),"ouse space: 1600x1000",FG),"invalid command left calibration intact",30)
        command("mousespace auto --confirm")
        wait(lambda:glyph_text_origin(shot(),"ouse space: 1280x800",FG),"root confirmed auto",30)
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
        wait(lambda:closed_cleanly(log()[at:],"logo32"),"clean logo close",30)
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
        wait(lambda:closed_cleanly(log()[at:],"logo32"),"second close via window button",30)
        wait(lambda:not art(),"second window gone",30)
        click(tx+20,ty-10)
        at=len(log());command("/bin/gfxinit.uelf")
        wait(lambda:"gfxinit: private window " in log()[at:],"private graphics preview",30)
        pos=wait(art,"graphics preview original artwork",30)
        click(pos[0]+5,pos[1]+1);at=len(log());key("esc")
        wait(lambda:closed_cleanly(log()[at:],"gfxinit"),"graphics preview closed",30)
        wait(lambda:not art(),"preview removed",30)
        click(tx+20,ty-10)
        at=len(log());command("gfxclear 203040")
        wait(lambda:"gfxclear: private window " in log()[at:],"private color preview",30)
        x,y=wait(lambda:color("203040",240),"private color pixels",30)
        assert color("5eead4",115),"terminal was erased"
        click(x+230,y-10)
        wait(lambda:closed_cleanly(log()[at:],"gfxclear"),"color preview closed",30)
        wait(lambda:not color("203040",240),"color preview removed",30)
        click(tx+20,ty-10)
        command("gfxclear 20304Z")
        wait(lambda:glyph_text_origin(shot(),"sage: gfxclear",FG),"bad color rejected",30)
        command("mousespace 1600 1000 --confirm")
        wait(lambda:glyph_text_origin(shot(),"ouse space: 1600x1000",FG),"calibrate before logout",30)
        # Actual desktop logout closes this session. Its temporary setting
        # must not survive into the next ordinary user's desktop.
        shells=log().count("Threaded shell created")
        w,h,_=shot()
        click(38,h-11,park=False);time.sleep(1.5)
        click(62,h-43,park=False);time.sleep(1);key("ret")
        wait(lambda:"[WM] logged out" in log(),"actual desktop logout",40)
        time.sleep(2)
        for k in ("down","tab",*"user","ret"):key(k)
        wait(lambda:log().count("Threaded shell created")>=shells+2,"next user's terminal",60)
        time.sleep(1.3)
        first=wait(lambda:color("5eead4",115),"new session terminal")
        prompt="user@kos:/$ "
        wait(lambda:focused_terminal_input(shot(),first,0,"",prompt=prompt),"new authenticated prompt",30)
        submit_terminal_command(shot,type_text,key,first,0,"mousespace",prompt=prompt)
        wait(lambda:glyph_text_origin(shot(),"ouse space: 1280x800",FG),"new session baseline restored",30)
        assert all(marker not in log() for marker in ("[MD] IRQ b=","[MD] POL b=","[MOUSE-IRQ] b=","[MOUSE->UI]"))


if __name__=="__main__":
    check_close_log_parser()
    iso,seed=[Path(p).resolve(strict=True) for p in sys.argv[1:3]]
    counts=[int(os.environ["KOS_QEMU_CPUS"])] if "KOS_QEMU_CPUS" in os.environ else [1,4]
    for cpus in counts:
        os.environ["KOS_QEMU_CPUS"]=str(cpus)
        for mode in ((sys.argv[3],) if len(sys.argv)>3 else ("text","foreign","gui","gui-user")):
            with tempfile.TemporaryDirectory(prefix="kos-presentation-") as raw:
                run(iso,seed,mode in ("gui","gui-user"),Path(raw),scenario=Probe(mode),legacy=(mode=="legacy"))
            print(f"Presentation bin {mode}: PASS ({cpus} vCPU)",flush=True)
