#!/usr/bin/env python3
"""Real verified queue applets, session ownership and bounded IPC metadata."""
import os,subprocess,sys,tempfile
from pathlib import Path
sys.dont_write_bytecode=True
from context_menu_test import wait
from shell_scrollback_test import (run,vga_text,TextProcessSession,glyph_text_origin,
                                    FG,submit_terminal_command,focused_terminal_input)
NAMES=("mqueues","mkmq","rmmq")
class Mqueues:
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
static unsigned req[11], snap[92];
int main(void){
 unsigned op=KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_MQ_CATALOG);
 if(__builtin_kos_syscall(op,1,(unsigned)snap,368)!=0||snap[0]!=368||snap[3]!=65536)return 1;
 if(__builtin_kos_syscall(op,1,(unsigned)snap,367)!=KOS_SC_E_ARGUMENT)return 2;
 if(__builtin_kos_syscall(op,1,0,368)!=KOS_SC_E_ADDRESS)return 3;
 if(__builtin_kos_syscall(op,2,0,44)!=KOS_SC_E_ADDRESS)return 4;
 if(__builtin_kos_syscall(op,7,(unsigned)req,44)!=KOS_SC_E_ARGUMENT)return 5;
 req[0]=44;req[1]=65;req[2]=256;req[3]='x';
 if(__builtin_kos_syscall(op,2,(unsigned)req,44)!=KOS_SC_E_ARGUMENT)return 6;
 req[1]=64;req[2]=1024;
 if(__builtin_kos_syscall(op,2,(unsigned)req,44)!=KOS_SC_E_ARGUMENT)return 7;
 req[1]=1;req[2]=1;req[4]=1;
 if(__builtin_kos_syscall(op,2,(unsigned)req,44)!=KOS_SC_E_ARGUMENT)return 8;
 req[4]=0;req[0]=43;
 if(__builtin_kos_syscall(op,2,(unsigned)req,44)!=KOS_SC_E_ARGUMENT)return 9;
 puts("MQ ABI BOUNDS PASS");return 0;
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
            cmd("mqueues","Own session queues (Ring 3): 0/8")
            cmd("mkmq ab 8 128","Created queue: ab (8 x 128 bytes)")
            cmd("/bin/mkmq.uelf abc 16 1024","Created queue: abc (16 x 1024 bytes)")
            cmd("/bin/mqueues.uelf","abc: 0/16 msgs x 1024 bytes")
            assert "ab: 0/8 msgs x 128 bytes" in screen()
            cmd("mkmq ab","queue already exists")
            cmd("mkmq bad/name","Usage: mkmq")
            cmd("mkmq too-big 64 1024","Usage: mkmq")
            cmd("mkmq too-many 65 1","Usage: mkmq")
            cmd("mkmq overflow 4294967296 1","Usage: mkmq")
            cmd("mqsend abc 0 hello","Sent 5 bytes (Ring 3)")
            cmd("mqrecv abc","Received 5 bytes from PID")
            assert "hello" in screen()
            cmd("/bin/rmmq.uelf ab","Removed queue: ab")
            cmd("rmmq ab","queue not found")
            for i in range(3):cmd(f"mkmq big{i}",f"Created queue: big{i}")
            cmd("mqueues","Reserved: 65536/65536 bytes")
            cmd("mkmq full 1 1","queue quota reached")
            cmd("rmmq big0","Removed queue: big0")
            for i in range(5):cmd(f"mkmq p{i} 1 1",f"Created queue: p{i}")
            cmd("mqueues","Own session queues (Ring 3): 8/8")
            cmd("mkmq full 1 1","queue quota reached")
            cmd("rmmq p0","Removed queue: p0")
            cmd("mkmq fresh 1 1","Created queue: fresh (1 x 1 bytes)")
            cmd("kcc-user --project -o /home/users/0/p.uelf ./home/users/0/p.c","p.uelf (",100)
            cmd("run-kcc-user /home/users/0/p.uelf","MQ ABI BOUNDS PASS",60)
            s.switch_to_user()
            cmd("mqueues","Own session queues (Ring 3): 0/8")
            assert "abc: 0/16 msgs" not in screen()
            cmd("rmmq abc","queue not found")
            cmd("mkmq abc 4 128","Created queue: abc (4 x 128 bytes)")
            cmd("mqueues","abc: 0/4 msgs x 128 bytes")
            cmd("rmmq abc","Removed queue: abc")
            cmd("mqueues","Own session queues (Ring 3): 0/8")
            return
        def tab():
            w,_,p=shot();n=p.find(bytes.fromhex("5eead4")*115)
            return (n//3%w,n//3//w) if n>=0 and n%3==0 else None
        first=wait(tab,"active queue terminal")
        def cmd(command,marker):
            submit_terminal_command(shot,type_text,key,first,0,"clear")
            submit_terminal_command(shot,type_text,key,first,0,command)
            wait(lambda:glyph_text_origin(shot(),marker[1:],FG),marker,30)
            wait(lambda:focused_terminal_input(shot(),first,0,""),"queue command returned prompt")
        cmd("mqueues","Own session queues (Ring 3): 0/8")
        cmd("mkmq gui 8 128","Created queue: gui (8 x 128 bytes)")
        cmd("/bin/mqueues.uelf","gui: 0/8 msgs x 128 bytes")
        cmd("mkmq gui","mkmq: queue already exists")
        cmd("/bin/rmmq.uelf gui","Removed queue: gui")
        cmd("mqueues","Own session queues (Ring 3): 0/8")

if __name__=="__main__":
    iso,seed=map(Path,sys.argv[1:3])
    modes=[sys.argv[3]] if len(sys.argv)==4 else ["text","gui","foreign"]
    for mode in modes:
        assert mode in ("text","gui","foreign")
        with tempfile.TemporaryDirectory(prefix="kos-mqueue-bin-") as directory:
            run(iso,seed,mode=="gui",Path(directory),scenario=Mqueues(mode))
        print(f"Mqueue BIN: PASS ({os.environ.get('KOS_QEMU_CPUS','2')} vCPU, {mode})",flush=True)
