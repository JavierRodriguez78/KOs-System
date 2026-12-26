#!/usr/bin/env python3
"""Installed HDA utilities through real text/graphics entry points; no host audio."""
from pathlib import Path
import os
import subprocess
import wave
from array import array
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from context_menu_test import wait
from shell_scrollback_test import (FG, ROOT_PROMPT, glyph_text_origin, run, vga_text,
                                    focused_terminal_input, submit_terminal_command, TextProcessSession)


class HardwareDiagnostics:
    skip_boot_enter = True
    def __init__(self, graphical, legacy, audio=True, foreign=False):
        self.graphical = graphical
        self.legacy = legacy
        self.audio = audio
        self.foreign = foreign

    def prepare(self, disk, work):
        self.vga = work / "vga.bin"
        self.serial = work / "serial.log"
        for name in ("hdainfo", "hdatone"):
            elf = subprocess.check_output(["mtype", "-i", str(disk), f"::/bin/{name}.uelf"])
            assert elf[:7] == b"\x7fELF\x01\x01\x01" and elf[16:20] == b"\x02\0\x03\0"
        if self.foreign:
            wrong = work / "foreign.uelf"
            wrong.write_bytes(subprocess.check_output(["mtype", "-i", str(disk), "::/bin/yield.uelf"]))
            for name in ("hdainfo", "hdatone"):
                subprocess.run(["mcopy", "-o", "-i", str(disk), str(wrong), f"::/bin/{name}.uelf"], check=True)

    def qemu_args(self, _work):
        args = ["-netdev", "user,id=diagnostics,restrict=on", "-device", "e1000,netdev=diagnostics"]
        if self.audio:
            args += ["-audiodev", "none,id=diag_audio", "-device", "intel-hda",
                      "-device", "hda-duplex,audiodev=diag_audio"]
        return args

    def exercise(self, shot, q, type_text, key):
        def text_screen():
            q("pmemsave", val=0xB8000, size=4000, filename=str(self.vga))
            return vga_text(self.vga.read_bytes())

        if self.graphical:
            def active_tab():
                w, _, p = shot()
                at = p.find(bytes.fromhex("5eead4")*115)
                return (at//3 % w, at//3//w) if at >= 0 and at%3 == 0 else None
            first = wait(active_tab, "focused diagnostic terminal")
            def submitted(value):
                submit_terminal_command(shot,type_text,key,first,0,value)
            def shown(value):
                return glyph_text_origin(shot(),value[1:],FG)
            def ready():
                return focused_terminal_input(shot(),first,0,"")
        else:
            def current_prompt():
                rows=text_screen().splitlines()
                candidates=[i for i,line in enumerate(rows) if line==ROOT_PROMPT.rstrip()]
                return candidates[-1] if candidates else None
            def ready():
                return current_prompt() is not None
            def shown(value):
                return value in text_screen()
            def submitted(value):
                wait(ready,"diagnostic prompt")
                row=current_prompt()
                for end,ch in enumerate(value,1):
                    type_text(ch)
                    wait(lambda: text_screen().splitlines()[row]==(ROOT_PROMPT+value[:end]).rstrip(),
                         f"text input {value[:end]}",5)
                key("ret")
        def clear():
            submitted("clear")
            wait(ready,"cleared diagnostic terminal")
        def expect(command, result):
            clear()
            submitted(command)
            wait(lambda: shown(result), result, 30)
            wait(ready,"diagnostic command completed")
        def snapshot_logged():
            return "e1000: RX register snapshot" in self.serial.read_text(errors="replace")
        if self.foreign:
            for name in ("hdainfo","hdatone"):
                for spelling in (name,f"/bin/{name}.uelf"):
                    expect(spelling,"install matching /bin/"+name+".uelf")
        elif not self.audio:
            for spelling in ("hdainfo","/bin/hdainfo.uelf","hdatone","/bin/hdatone.uelf"):
                expect(spelling,"no PCM output available")
            assert not shown("played 96000 frames")
        else:
            if self.legacy:
                expect("/bin/rxsnap.uelf","rxsnap: redacted software counters only")
                assert not snapshot_logged()
                expect("rxsnap","Snapshot logged to kernel logger")
                wait(snapshot_logged,"e1000 driver snapshot")
            else:
                expect("rxsnap","rxsnap: redacted software counters only")
                assert not snapshot_logged()
            for spelling in ("hdainfo","/bin/hdainfo.uelf"):
                expect(spelling,"HDA PCM output (Ring 3)")
                assert shown("Intel HDA analog out")
                assert not shown("bar0=") and not shown("DMA address")
            expect("hdatone 440x 150","Usage: hdatone")
            expect("hdatone 440 150","hdatone: played 7200 frames")
            expect("/bin/hdatone.uelf 440 150","hdatone: played 7200 frames")
            clear()
            submitted("hdatone 440 8000")
            wait(lambda: shown("hdatone: playing"),"tone started")
            key("q")
            wait(lambda: shown("hdatone: stopped"),"tone cancelled")
            wait(ready,"cancelled tone returned prompt")
            assert not shown("played 384000")
            # Closing the cancelled stream must not retain its buffer/handle.
            # Reopen immediately with the same applet, then exercise existing PCM client.
            expect("hdatone 440 100","hdatone: played 4800 frames")
            if not self.legacy:
                expect("audiodemo play 440 150","played 7200 frames")
        print(f"Hardware diagnostics: PASS ({'graphics' if self.graphical else 'text'}, "
              f"{'legacy' if self.legacy else 'protected'}, "
              f"{'foreign' if self.foreign else 'HDA' if self.audio else 'no HDA'}, "
              f"{os.environ.get('KOS_QEMU_CPUS','2')} vCPU)", flush=True)


class ToneCapture(HardwareDiagnostics):
    """Probe only the installed test tone; analyse the VM output, not host audio."""
    def qemu_args(self,work):
        return ["-audiodev",f"wav,id=out,path={work/'tone.wav'}","-device","intel-hda",
                "-device","hda-duplex,audiodev=out"]

    def exercise(self,shot,q,type_text,key):
        def screen():
            q("pmemsave",val=0xb8000,size=4000,filename=str(self.vga))
            return vga_text(self.vga.read_bytes())
        session=TextProcessSession(screen,type_text,key)
        session.command("hdatone 700 1500 --volume 20","hdatone: played 72000 frames")
        session.command("hdainfo","HDA PCM output (Ring 3)")

    @staticmethod
    def verify_capture(path):
        with wave.open(str(path),"rb") as wav:
            assert wav.getnchannels()==2 and wav.getsampwidth()==2
            rate=wav.getframerate()
            assert rate in (44100,48000),rate
            pcm=array("h",wav.readframes(wav.getnframes()))
        if sys.byteorder!="little":
            pcm.byteswap()
        left=pcm[::2]
        stride=rate//20
        matches=0
        for start in range(0,len(left)-stride,stride):
            block=left[start:start+stride]
            edges=sum(a<0<=b for a,b in zip(block,block[1:]))
            if max(block)>1000 and min(block)<-1000 and 33<=edges<=37:
                matches+=1
        assert matches>=5,("missing 700 Hz PCM",matches)
        assert max(abs(x) for x in pcm)<=6600,"PCM exceeded requested peak amplitude"
        print(f"hdatone: actual 700 Hz WAV capture, bounded gain PASS ({os.environ.get('KOS_QEMU_CPUS','2')} vCPU, {matches*50} ms)",flush=True)


def capture(iso,seed):
    with tempfile.TemporaryDirectory(prefix="kos-hda-tone-capture-") as directory:
        work=Path(directory)
        scenario=ToneCapture(False,False)
        run(iso,seed,False,work,scenario=scenario,legacy=False)
        scenario.verify_capture(work/"tone.wav")


if __name__ == "__main__":
    if len(sys.argv) not in (3, 5, 6):
        raise SystemExit("usage: ring3_hardware_diagnostics_test.py ISO SEED [text|graphics protected|legacy [hda|absent|foreign|capture]]")
    iso, seed = map(Path, sys.argv[1:3])
    cases = [(False,False,True,False),(True,False,True,False),
             (False,True,True,False),(True,True,True,False),
             (False,False,False,False),(True,False,False,False),(False,False,True,True)]
    if len(sys.argv) >= 5:
        mode, boot = sys.argv[3:5]
        variant = sys.argv[5] if len(sys.argv)==6 else "hda"
        if variant=="capture":
            if mode!="text" or boot!="protected":
                raise SystemExit("capture requires protected text console")
            capture(iso,seed)
            raise SystemExit(0)
        if mode not in ("text","graphics") or boot not in ("protected","legacy") or variant not in ("hda","absent","foreign"):
            raise SystemExit("invalid console, boot mode or audio variant")
        cases = [(mode=="graphics",boot=="legacy",variant!="absent",variant=="foreign")]
    for graphical, legacy, audio, foreign in cases:
        with tempfile.TemporaryDirectory(prefix="kos-hw-diag-") as directory:
            run(iso,seed,graphical,Path(directory),
                scenario=HardwareDiagnostics(graphical,legacy,audio,foreign),legacy=legacy)

    if len(sys.argv)==3:
        capture(iso,seed)
