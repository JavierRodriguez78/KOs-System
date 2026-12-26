#!/usr/bin/env python3
"""Real verified pipe applets, session ownership and bounded IPC metadata."""
import os,subprocess,sys,tempfile
from pathlib import Path
sys.dont_write_bytecode=True
from context_menu_test import wait
from shell_scrollback_test import (run,vga_text,TextProcessSession,glyph_text_origin,
                                    FG,submit_terminal_command,focused_terminal_input)
NAMES=("pipes","mkpipe","rmpipe")
class Pipes:
    skip_boot_enter=True
    def __init__(self,mode):self.mode=mode
    def prepare(self,disk,work):
        self.vga=work/"vga"
        for name in NAMES:
            b=subprocess.check_output(["mtype","-i",str(disk),f"::/bin/{name}.uelf"])
            assert b[:7]==b"\x7fELF\x01\x01\x01" and b[16:20]==b"\x02\0\x03\0"
        if self.mode=="foreign":
            f=work/"foreign.uelf";f.write_bytes(subprocess.check_output(["mtype","-i",str(disk),"::/bin/yield.uelf"]))
            for name in NAMES:subprocess.run(["mcopy","-o","-i",str(disk),str(f),f"::/bin/{name}.uelf"],check=True)
        if self.mode=="text":
            for folder in ("::/home/users","::/home/users/0"):
                if subprocess.run(["mdir","-i",str(disk),folder],capture_output=True).returncode:
                    subprocess.run(["mmd","-i",str(disk),folder],check=True)
            source=work/"p.c"
            source.write_text(r"""#include <stdio.h>
#include <kos/user_syscall.h>
static unsigned req[10], snap[74];
int main(void){
 unsigned op=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_PIPE_CATALOG);
 if(__builtin_kos_syscall(op,1,(unsigned)snap,296)!=0||snap[0]!=296)return 1;
 if(__builtin_kos_syscall(op,1,(unsigned)snap,295)!=KOS_SC_E_ARGUMENT)return 2;
 if(__builtin_kos_syscall(op,1,0,296)!=KOS_SC_E_ADDRESS)return 3;
 if(__builtin_kos_syscall(op,2,0,40)!=KOS_SC_E_ADDRESS)return 4;
 if(__builtin_kos_syscall(op,7,(unsigned)req,40)!=KOS_SC_E_ARGUMENT)return 5;
 req[0]=40;req[1]=8193;req[2]='x';
 if(__builtin_kos_syscall(op,2,(unsigned)req,40)!=KOS_SC_E_ARGUMENT)return 6;
 req[1]=256;req[3]=1;
 if(__builtin_kos_syscall(op,2,(unsigned)req,40)!=KOS_SC_E_ARGUMENT)return 7;
 puts("PIPE ABI BOUNDS PASS");return 0;
}
""")
            subprocess.run(["mcopy","-i",str(disk),str(source),"::/home/users/0/p.c"],check=True)
    def qemu_args(self,_):return []
    def exercise(self,shot,q,type_text,key):
        def screen():
            q("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        if self.mode!="gui":
            s=TextProcessSession(screen,type_text,key)
            cmd=s.command
            if self.mode=="foreign":
                for n in NAMES:
                    for command in (n,f"/bin/{n}.uelf"):cmd(command,f"install matching /bin/{n}.uelf")
                return
            cmd("pipes","Own session pipes (Ring 3): 0/8")
            cmd("mkpipe ab 1024","Created pipe: ab (1024 bytes)")
            cmd("/bin/mkpipe.uelf abc 8192","Created pipe: abc (8192 bytes)")
            cmd("/bin/pipes.uelf","abc: 8192 bytes")
            assert "ab: 1024 bytes" in screen()
            cmd("mkpipe ab","pipe already exists")
            cmd("mkpipe bad/name","Usage: mkpipe")
            cmd("mkpipe shell-input","Usage: mkpipe")
            cmd("mkpipe too-big 8193","Usage: mkpipe")
            cmd("/bin/rmpipe.uelf ab","Removed pipe: ab")
            cmd("rmpipe ab","pipe not found")
            cmd("pipes","Own session pipes (Ring 3): 1/8")
            for i in range(7):cmd(f"mkpipe p{i}",f"Created pipe: p{i}")
            cmd("mkpipe full","pipe quota reached")
            cmd("rmpipe p0","Removed pipe: p0")
            cmd("mkpipe fresh 256","Created pipe: fresh (256 bytes)")
            cmd("kcc-user --project -o /home/users/0/p.uelf ./home/users/0/p.c","p.uelf (",100)
            cmd("run-kcc-user /home/users/0/p.uelf","PIPE ABI BOUNDS PASS",60)
            s.switch_to_user()
            cmd("pipes","Own session pipes (Ring 3): 0/8")
            assert "abc: 8192 bytes" not in screen()
            cmd("rmpipe abc","pipe not found")
            cmd("mkpipe abc 512","Created pipe: abc (512 bytes)")
            cmd("pipes","abc: 512 bytes")
            cmd("rmpipe abc","Removed pipe: abc")
            cmd("pipes","Own session pipes (Ring 3): 0/8")
            return
        def tab():
            w,_,p=shot();n=p.find(bytes.fromhex("5eead4")*115)
            return (n//3%w,n//3//w) if n>=0 and n%3==0 else None
        first=wait(tab,"active pipe terminal")
        def cmd(command,marker):
            submit_terminal_command(shot,type_text,key,first,0,"clear")
            submit_terminal_command(shot,type_text,key,first,0,command)
            wait(lambda:glyph_text_origin(shot(),marker[1:],FG),marker,30)
            wait(lambda:focused_terminal_input(shot(),first,0,""),"pipe command returned prompt")
        cmd("pipes","Own session pipes (Ring 3): 0/8")
        cmd("mkpipe gui 1024","Created pipe: gui (1024 bytes)")
        cmd("/bin/pipes.uelf","gui: 1024 bytes")
        cmd("mkpipe gui","mkpipe: pipe already exists")
        cmd("/bin/rmpipe.uelf gui","Removed pipe: gui")
        cmd("pipes","Own session pipes (Ring 3): 0/8")

if __name__=="__main__":
    iso,seed=map(Path,sys.argv[1:3])
    modes=[sys.argv[3]] if len(sys.argv)==4 else ["text","gui","foreign"]
    for mode in modes:
        assert mode in ("text","gui","foreign")
        with tempfile.TemporaryDirectory(prefix="kos-pipe-bin-") as directory:
            run(iso,seed,mode=="gui",Path(directory),scenario=Pipes(mode))
        print(f"Pipe BIN: PASS ({os.environ.get('KOS_QEMU_CPUS','2')} vCPU, {mode})",flush=True)
