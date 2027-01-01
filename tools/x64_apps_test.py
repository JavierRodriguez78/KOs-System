#!/usr/bin/env python3
"""The x86-64 session under OVMF (#389): the shell, file commands and a Ring 3
window, from the image's KOS64DATA partition.

Boots a copy of the UEFI image (tools/x64_efi_image.py --data-dir: GPT, ESP,
KOS64DATA with /bin, /home, /tmp) in qemu-system-x86_64 with OVMF, twice
(q35 with 4 vCPUs, pc with 1), QMP on a socket, and types into the
desktop's terminal (QMP send-key, a US keyboard):

  the shell       /bin/sh.elf, started by the kernel from the disk: pwd, cd,
                  help, a command that does not exist, exit (the kernel starts
                  it again)
  files           ls (the i386 ls.c, rebuilt), cat, mkdir, echo > and >>,
                  mv, rm; the policy: /bin and / refused, /home and /tmp
                  written
  a window        gfxdemo (the i386 program, rebuilt): its window on the
                  screen (QMP screendump), an arrow key held moves its
                  square, Esc closes it; again, closed by its close box
                  (the PS/2 mouse)

After QEMU ends, on the host: the files written are on the partition
(mtools), fsck.fat finds it clean, and every sector outside KOS64DATA is as
it was (the kernel wrote nowhere else).

usage: x64_apps_test.py EFI_IMAGE OVMF_CODE OVMF_VARS
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from kos_keys import keys  # noqa: E402
from x64_desktop_test import Vm  # noqa: E402
import arch_matrix  # noqa: E402  (CI evidence, #390)

SECTOR = 512
GREEN, ORANGE, TITLE_ACTIVE = 0x20C040, 0xFF8020, 0x3A6EA5
WINDOW = re.compile(r'KOS64: gfx: process (\d+) opened window (\d+) "gfxdemo" 320x200')
POINTER = re.compile(r"KOS64: desktop: pointer at \((\d+), (\d+)\)")
KOS_DATA_TYPE = bytes.fromhex("36534f4b3436414454414b4f53363464")


def partitions(img: Path):
    """The GPT's entries: [(type bytes, first, last)]"""
    with open(img, "rb") as f:
        f.seek(SECTOR)
        head = f.read(92)
        lba, count, size = struct.unpack_from("<QII", head, 72)
        f.seek(lba * SECTOR)
        table = f.read(count * size)
    out = []
    for i in range(count):
        e = table[i * size:(i + 1) * size]
        if e[:16] != bytes(16):
            out.append((e[:16], *struct.unpack_from("<QQ", e, 32)))
    return out


class Session:
    def __init__(self, vm: Vm):
        self.vm = vm
        self.commands = 0

    def type(self, text: str, enter: bool = True) -> None:
        for c in text + ("\n" if enter else ""):
            self.vm.q("send-key", keys=[{"type": "qcode", "data": k} for k in keys(c, "us")], **{"hold-time": 40})
            time.sleep(0.08)

    def run(self, cmd: str, seconds: float = 40) -> str:
        """Type a command; what it printed before the next prompt"""
        mark = len(self.vm.log())
        self.type(cmd)
        self.commands += 1
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            out = self.vm.log()[mark:]
            start = out.find("KOS64: desktop: line typed for the shell\n")
            if start >= 0:
                rest = out[start:].split("\n", 1)[1]
                m = re.search(r"kos:[^\n$]*\$ ", rest)
                if m:
                    lines = [ln for ln in rest[:m.start()].split("\n") if not ln.startswith("KOS64:")]
                    return "\n".join(lines).strip("\n")
            if "KOS64: halted" in out or "KOS64: kernel panic" in out:
                raise AssertionError(f"the kernel stopped:\n{self.vm.log()[-3000:]}")
            time.sleep(0.2)
        raise AssertionError(f"no prompt after {cmd!r}:\n{self.vm.log()[-3000:]}")

    def expect(self, cmd: str, *wanted: str) -> str:
        out = self.run(cmd)
        for w in wanted:
            assert w in out, f"{cmd!r}: no {w!r} in:\n{out}"
        return out


def pointer(vm: Vm, start: int = 0):
    found = POINTER.findall(vm.log()[start:])
    return tuple(map(int, found[-1])) if found else None


def gfx(s: Session, vm: Vm) -> str:
    # gfxdemo: its window on the screen, focused (green frame), its square
    mark = len(vm.log())
    s.type("gfxdemo")
    vm.wait("opened window", 40, mark)
    m = WINDOW.search(vm.log()[mark:])
    assert m, vm.log()[-2000:]
    vm.wait("gfxdemo: arrows move the square", 20, mark)
    time.sleep(1.5)
    w, h, at = vm.screen()
    cx, cy = 120 + 2, 28 + 40 + 26             # the first window's client area (x64_desktop.hpp)
    assert at(cx + 1, cy + 1) == GREEN, f"no focused gfxdemo frame at ({cx}, {cy}): {at(cx + 1, cy + 1):06x}"
    sq = (cx + 148 + 12, cy + 88 + 12)
    assert at(*sq) == ORANGE, f"no square: {at(*sq):06x}"
    assert at(cx - 2 + 10, cy - 26 + 2) == TITLE_ACTIVE, "the window's title is not active"
    # Right arrow held for a second: the square moves right
    vm.q("send-key", keys=[{"type": "qcode", "data": "right"}], **{"hold-time": 1000})
    time.sleep(2.0)
    _, _, at = vm.screen()
    assert at(*sq) != ORANGE, "the square did not leave its place"
    moved = [x for x in range(sq[0], cx + 320) if at(x, sq[1]) == ORANGE]
    assert moved and min(moved) > sq[0] + 30, f"the square did not move right: {moved[:3]}"
    # Esc: the window closes, the program ends and says what it saw
    mark2 = len(vm.log())
    vm.q("send-key", keys=[{"type": "qcode", "data": "esc"}])
    vm.wait("gfxdemo: closed cleanly", 20, mark2)
    out = vm.log()[mark2:]
    assert re.search(r"KOS64: gfx: process \d+ closed window \d+", out), out
    stats = re.search(r"key downs (\d+) \(\+(\d+) repeats\), key ups (\d+), focus in (\d+)", out)
    assert stats and int(stats.group(1)) >= 2 and int(stats.group(4)) >= 1, out
    vm.wait("kos:", 20, mark2)
    time.sleep(0.5)
    _, _, at = vm.screen()
    assert at(cx + 1, cy + 1) != GREEN, "the window is still on the screen"

    # Again: closed with the mouse, on its close box
    mark = len(vm.log())
    s.type("gfxdemo")
    vm.wait("gfxdemo: arrows move the square", 40, mark)
    time.sleep(1)
    here = pointer(vm) or (w // 2, h // 2)
    fx, fy, fw = 120, 28 + 40, 320 + 4
    box = (fx + fw - 18 - 4 + 9, fy + (26 - 18) // 2 + 9)
    mark = len(vm.log())
    vm.move(box[0] - here[0], box[1] - here[1])
    vm.wait(f"pointer at ({box[0]}, {box[1]})", 20, mark)
    vm.click()
    vm.wait("gfxdemo: closed cleanly", 20, mark)
    out = vm.log()[mark:]
    assert "close requests 1" in out, out
    vm.wait("kos:", 20, mark)
    return f"gfxdemo window {m.group(2)}: drawn, square moved by a held arrow, closed by Esc and by its close box"


def run(work: Path, image: Path, ovmf, machine: str = "q35", smp: int = 4) -> str:
    img = work / "disk.img"
    shutil.copyfile(image, img)
    before = img.read_bytes()
    parts = partitions(img)
    data = [p for p in parts if p[0] == KOS_DATA_TYPE]
    assert len(data) == 1, f"the image has no KOS64DATA partition: {parts}"
    first, last = data[0][1], data[0][2]

    vm = Vm(work, img, [], ovmf, machine, smp, snapshot=False, memory="512",
            name=f"x86_64-uefi-apps-{machine}-{smp}cpu")
    try:
        text = vm.wait("KOS64: session: shell started (pid", 180)
        assert "KOS64: error:" not in text and ": FAIL" not in text, f"an error line\n{text[-3000:]}"
        assert re.search(r'KOS64: blk: \S+: GPT, KOs data partition 2 "KOS64DATA": sectors '
                         rf'{first}-{last} \(\d+ MiB\): writable inside it only', text), text[-3000:]
        assert "KOS64: session: FAT32 data partition mounted (" in text and "/bin holds 7 files" in text
        vm.wait("kos:/$ ", 30)
        vm.connect()
        time.sleep(1)
        s = Session(vm)

        # The shell
        assert s.run("pwd") == "/"
        s.expect("help", "built in: cd", "programs: ls")
        s.expect("nosuch", "sh: nosuch: command not found")
        out = s.expect("ls /bin", "SH.ELF", "LS.ELF", "CAT.ELF", "GFXDEMO.ELF")
        assert len(out.split()) == 7, out
        s.expect("ls", "BIN/", "HOME/", "TMP/")
        # Files
        assert s.run("cd /home") == ""
        assert s.run("pwd") == "/home"
        s.expect("cat readme.txt", "Welcome to the KOs x86-64 session (#389).", "/tmp   scratch space")
        assert s.run("mkdir notes") == ""
        assert s.run("echo hello from x86-64 > notes/a.txt") == ""
        assert s.run("echo second line >> notes/a.txt") == ""
        assert s.run("cat notes/a.txt") == "hello from x86-64\nsecond line"
        assert s.run("echo replaced > notes/a.txt") == ""
        assert s.run("cat notes/a.txt") == "replaced"
        assert s.run("mv notes/a.txt notes/b.txt") == ""
        s.expect("ls -l notes", "file 9 b.txt")
        s.expect("cat notes/a.txt", "cat: not found: notes/a.txt")
        assert s.run("cd notes") == "" and s.run("pwd") == "/home/notes"
        assert s.run("rm b.txt") == "" and s.run("ls") == ""
        assert s.run("cd ..") == ""
        assert s.run("mkdir -p /tmp/deep/er") == ""
        assert s.run('echo "kept  after  QEMU" > /tmp/deep/er/keep.txt') == ""
        # The policy and the errors
        s.expect("echo x > /bin/x.txt", "echo: access denied: /bin/x.txt")
        s.expect("rm /bin/sh.elf", "rm: access denied: /bin/sh.elf")
        s.expect("mkdir /new", "mkdir: access denied: /new")
        s.expect("mv /home/readme.txt /bin/r.txt", "mv: access denied")
        s.expect("rm /tmp/deep", "rm: is a directory: /tmp/deep")
        s.expect("cat /nothing.txt", "cat: not found: /nothing.txt")
        s.expect("cd /nowhere", "cd: not found: /nowhere")
        s.expect("ls /bin/sh.elf", "ls: not found: /bin/sh.elf")
        # A Ring 3 window
        shown = gfx(s, vm)
        # exit: the kernel starts the shell again
        mark = len(vm.log())
        s.type("exit 3")
        vm.wait("KOS64: session: shell started (pid", 30, mark)
        assert "KOS64: session: the shell ended; it starts again in 1 s" in vm.log()[mark:]
        vm.wait("kos:/$ ", 20, mark)
        assert s.run("cat /tmp/deep/er/keep.txt") == "kept  after  QEMU"
        commands = s.commands
        final = vm.log()
        assert "KOS64: kernel panic" not in final and "KOS64: halted" not in final
        assert "KOS64: error:" not in final, final[-3000:]
    finally:
        vm.close()

    # On the host: the files, a clean volume, nothing written outside it
    after = img.read_bytes()
    lo, hi = first * SECTOR, (last + 1) * SECTOR
    assert after[:lo] == before[:lo] and after[hi:] == before[hi:], "a sector outside KOS64DATA changed"
    assert after[lo:hi] != before[lo:hi], "nothing was written to KOS64DATA"
    part = work / "data.img"
    part.write_bytes(after[lo:hi])
    env = dict(os.environ, MTOOLS_SKIP_CHECK="1")
    kept = subprocess.run(["mtype", "-i", str(part), "::/tmp/deep/er/keep.txt"], capture_output=True, text=True,
                          env=env)
    assert kept.stdout == "kept  after  QEMU\n", kept
    notes = subprocess.run(["mdir", "-b", "-i", str(part), "::/home/notes"], capture_output=True, text=True, env=env)
    assert notes.returncode == 0 and notes.stdout.strip() == "", notes
    fsck = subprocess.run(["fsck.fat", "-n", str(part)], capture_output=True, text=True)
    assert fsck.returncode == 0, f"fsck.fat:\n{fsck.stdout}{fsck.stderr}"
    changed = sum(1 for i in range(lo, hi, SECTOR) if after[i:i + SECTOR] != before[i:i + SECTOR])
    return (f"shell, {commands} commands, {shown}; {changed} sectors written, all inside KOS64DATA "
            f"(sectors {first}-{last}); the volume clean for fsck.fat")


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 2
    image, code, nvars = (Path(a).resolve() for a in sys.argv[1:])
    for path, what in ((image, "UEFI image"), (code, "OVMF code"), (nvars, "OVMF vars")):
        if not path.is_file():
            print(f"{what} not found: {path}")
            return 2
    for tool in ("qemu-system-x86_64", "mtype", "fsck.fat"):
        if not shutil.which(tool):
            print(f"{tool} not found (Debian/Ubuntu: qemu-system-x86, mtools, dosfstools)")
            return 2
    for machine, smp in (("q35", 4), ("pc", 1)):
        with tempfile.TemporaryDirectory(prefix="kos-x64-apps-") as raw:
            summary = run(Path(raw), image, (code, nvars), machine, smp)
        print(f"OVMF {machine}, {smp} vCPU: {summary}: PASS", flush=True)
        arch_matrix.record("x86_64", "uefi", smp, "apps", True, f"{machine}: {summary}"[:200])
    print("x86-64 session (shell, files, a Ring 3 window) under OVMF: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
