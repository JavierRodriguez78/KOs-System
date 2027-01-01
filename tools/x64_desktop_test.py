#!/usr/bin/env python3
"""The x86-64 base drivers and first desktop under OVMF (#388).

Boots the UEFI image (tools/x64_efi_image.py) in qemu-system-x86_64 with
OVMF, the boot disk and three more virtio-blk disks, QMP on a socket:

  test.img     a KOs test disk (sector 0: "KOS64 TEST DISK", 63 pattern
               sectors, scratch sector 100 writable): read, pattern checked,
               a write to sector 0 refused by the driver, the scratch sector
               written with a nonce and read back
  locked.img   a test disk that does not allow writes: read only
  foreign.img  random bytes, as a real disk would hold: not a test disk,
               read only
After the run every image is compared with its copy from before: only
test.img's sector 100 may differ, and it must hold the nonce the kernel
printed. No host disk is ever attached: the images are files in a
temporary directory.

On the screen (QMP screendump of the GOP framebuffer): the bar, the window's
title, the pointer; typing "help" and "disks" + Enter (QMP send-key, PS/2
keyboard) changes the window and the kernel answers; mouse moves (QMP
input-send-event rel, PS/2 mouse) move the pointer, the pixels under it
restored; a click outside the window makes its title inactive, a click
inside active again.

Machines: q35 with 4 vCPUs, then pc (i440fx) with 1 vCPU.

usage: x64_desktop_test.py KERNEL_ELF GRUB_EFI_DIR GRUB_CFG OVMF_CODE OVMF_VARS
"""
import json
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from x64_uefi_boot_test import build_image  # noqa: E402
import arch_matrix  # noqa: E402  (CI evidence, #390)

SECTOR = 512
BAR, TITLE_ACTIVE, TITLE_INACTIVE = 0x151C26, 0x3A6EA5, 0x505A66
TEXT, POINTER, EDGE = 0xC8D3DE, 0xFFFFFF, 0x000000
DRAWN = re.compile(r"KOS64: desktop: drawn on the UEFI GOP framebuffer (\d+)x(\d+) \(pitch (\d+)\), window (\d+)x(\d+) "
                   r"at \((\d+), (\d+)\), pointer at \((\d+), (\d+)\), read back: PASS")
NONCE = re.compile(r"KOS64: blk: (\S+): scratch sector 100 written with nonce (0x[0-9a-f]+) and read back: PASS")


def test_disk(path: Path, writable: bool) -> None:
    s0 = bytearray(SECTOR)
    s0[:16] = b"KOS64 TEST DISK\0"
    struct.pack_into("<IIII", s0, 16, 1, 63, 1 if writable else 0, 100 if writable else 0)
    struct.pack_into("<I", s0, 32, sum(s0[:32]))
    img = bytearray(s0)
    for sec in range(1, 2048):
        img += bytes(((sec * 31 + i * 7 + 0x5A) & 0xFF) for i in range(SECTOR)) if sec <= 63 else bytes(SECTOR)
    path.write_bytes(img)


class Vm:
    def __init__(self, work: Path, boot_img: Path, disks, ovmf, machine: str, smp: int, snapshot: bool = True,
                 memory: str = "256", name: str = ""):
        self.name = name or f"x86_64-uefi-desktop-{machine}-{smp}cpu"
        self.serial, self.qmp = work / "serial.log", work / "qmp.sock"
        for p in (self.serial, self.qmp):
            p.unlink(missing_ok=True)
        nvram = work / "vars.fd"
        shutil.copyfile(ovmf[1], nvram)
        cmd = ["qemu-system-x86_64", "-accel", "tcg", "-cpu", "qemu64", "-machine", machine, "-smp", str(smp),
               "-m", memory, "-display", "none", "-monitor", "none", "-serial", f"file:{self.serial}", "-no-reboot",
               "-qmp", f"unix:{self.qmp},server=on,wait=off",
               "-drive", f"file={boot_img},format=raw,if=virtio" + (",snapshot=on" if snapshot else ""),
               "-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={ovmf[0]}",
               "-drive", f"if=pflash,format=raw,unit=1,file={nvram}"]
        for d in disks:
            cmd += ["-drive", f"file={d},format=raw,if=virtio"]
        self.vm = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
        self.sock = None
        self.work = work

    def log(self) -> str:
        return self.serial.read_bytes().decode(errors="replace").replace("\r", "") if self.serial.exists() else ""

    def wait(self, what: str, seconds: float = 30, start: int = 0) -> str:
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            text = self.log()
            if what in text[start:]:
                return text
            if "KOS64: halted" in text:
                raise AssertionError(f"the kernel halted:\n{text[-2500:]}")
            if self.vm.poll() is not None:
                raise AssertionError(f"QEMU ended:\n{text[-1500:]}")
            time.sleep(0.2)
        raise AssertionError(f"no {what!r} in {seconds:.0f} s:\n{self.log()[-2500:]}")

    def connect(self) -> None:
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(20)
        self.sock.connect(str(self.qmp))
        self.stream = self.sock.makefile("rwb")
        self.stream.readline()
        self.q("qmp_capabilities")

    def q(self, name: str, **args):
        self.stream.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
        self.stream.flush()
        while True:
            reply = json.loads(self.stream.readline())
            if "error" in reply:
                raise RuntimeError(reply["error"])
            if "return" in reply:
                return reply["return"]

    def type(self, text: str) -> None:
        for c in text:
            self.q("send-key", keys=[{"type": "qcode", "data": c}], **{"hold-time": 40})
            time.sleep(0.12)
        self.q("send-key", keys=[{"type": "qcode", "data": "ret"}], **{"hold-time": 40})

    def move(self, dx: int, dy: int) -> None:
        # In steps: QEMU's PS/2 mouse keeps what does not fit its queue
        # until the next event
        while dx or dy:
            sx, sy = max(-100, min(100, dx)), max(-100, min(100, dy))
            self.q("input-send-event", events=[{"type": "rel", "data": {"axis": "x", "value": sx}},
                                               {"type": "rel", "data": {"axis": "y", "value": sy}}])
            dx, dy = dx - sx, dy - sy
            time.sleep(0.05)

    def click(self) -> None:
        for down in (True, False):
            self.q("input-send-event", events=[{"type": "btn", "data": {"button": "left", "down": down}}])
            time.sleep(0.15)

    def screen(self):
        out = self.work / "screen.ppm"
        out.unlink(missing_ok=True)
        self.q("screendump", filename=str(out))
        data = out.read_bytes()
        head = data.split(b"\n", 3)
        assert head[0] == b"P6", "screendump is not a PPM"
        w, h = map(int, head[1].split())
        px = head[3]

        def at(x, y):
            i = (y * w + x) * 3
            return px[i] << 16 | px[i + 1] << 8 | px[i + 2]
        return w, h, at

    def close(self) -> None:
        try:
            if self.sock:
                self.q("quit")
        except Exception:
            pass
        try:
            self.vm.wait(10)
        except subprocess.TimeoutExpired:
            self.vm.kill()
            self.vm.wait()
        arch_matrix.keep_serial(self.serial, self.name)      # CI evidence (#390)


def count(at, x0, y0, x1, y1, color) -> int:
    return sum(1 for y in range(y0, y1) for x in range(x0, x1) if at(x, y) == color)


def run(work: Path, boot_img: Path, ovmf, machine: str, smp: int, full: bool) -> str:
    disks = {"test": work / "test.img", "locked": work / "locked.img", "foreign": work / "foreign.img"}
    test_disk(disks["test"], True)
    test_disk(disks["locked"], False)
    disks["foreign"].write_bytes(random.Random(388).randbytes(2048 * SECTOR))
    before = {k: p.read_bytes() for k, p in disks.items()}
    vm = Vm(work, boot_img, list(disks.values()), ovmf, machine, smp)
    try:
        text = vm.wait("KOS64: desktop: waiting for the keyboard and the mouse", 150)
        assert "KOS64: error:" not in text and ": FAIL" not in text, f"an error line\n{text[-2500:]}"
        # PCI: the display controller named, never probed; BARs with their width
        assert re.search(r"KOS64: pci: the firmware's framebuffer 0x[0-9a-f]+ is in BAR\d of display controller \S+: "
                         r"scanned out by the firmware's mode, its BARs never probed", text), text[-3000:]
        pci = re.search(r"KOS64: pci: (\d+) functions, (\d+) 64-bit memory BARs \((\d+) above 4 GiB\), 0 unusable BARs", text)
        assert pci, text[-3000:]
        mapped = re.findall(r"KOS64: blk: (\S+) BAR(\d) \((mem32|mem64|mem64 above 4 GiB)\) (0x[0-9a-f]+) mapped at "
                            r"(0xffffc0[0-9a-f]+)", text)
        assert len(mapped) == 4, f"four virtio disks' registers mapped\n{text[-3000:]}"
        dmas = re.findall(r"virtio-blk [0-9a-f]{4}: (\d+) sectors .*; queue of (\d+) entries; DMA mask 64 bits "
                          r"\(VIRTIO_F_VERSION_1\), pages (0x[0-9a-f]+) (0x[0-9a-f]+) (0x[0-9a-f]+) within it", text)
        assert len(dmas) == 4 and all(int(d[0]) == 2048 for d in dmas[1:]), text[-3000:]
        # Storage: the boot disk and the foreign one only read; the test disks checked
        assert text.count(": not a KOs test disk") == 2, text[-3000:]
        assert "(sector 0 has a boot signature): only read, never written" in text
        assert text.count(": KOs test disk, 63 pattern sectors read, all match") == 2, text[-3000:]
        assert text.count("KOS64: blk: a write to sector 0 refused by the test-disk rule: PASS") == 2
        assert "KOS64: blk: the test disk does not allow writes: only read" in text
        nonce = NONCE.search(text)
        assert nonce, f"scratch sector\n{text[-3000:]}"
        assert "KOS64: blk: 4 virtio disks, " in text and ", 1 writes (test disks' scratch sectors and KOs data partitions only)" in text
        assert "KOS64: ps2: i8042 keyboard (IRQ 1, acknowledged) and mouse (IRQ 12, acknowledged) enabled" in text
        m = DRAWN.search(text)
        assert m, f"desktop\n{text[-2000:]}"
        w, h, pitch, ww, wh, wx, wy, px, py = map(int, m.groups())
        assert (px, py) == (w // 2, h // 2)
        above = int(pci.group(3))

        vm.connect()
        sw, sh, at = vm.screen()
        assert (sw, sh) == (w, h), f"screen {sw}x{sh}, framebuffer {w}x{h}"
        assert at(w - 1, 2) == BAR and at(wx + ww - 3, wy + 2) == TITLE_ACTIVE, "bar or title not on the screen"
        assert at(px, py) == EDGE and at(px + 1, py + 2) == POINTER, "no pointer on the screen"
        body = (wx + 2, wy + 26, wx + ww - 2, wy + wh - 2)
        text_before = count(at, *body, TEXT)
        assert text_before > 2000, "no text in the window"

        # Keys: a command and its answer, on the serial line and on the screen
        mark = len(vm.log())
        vm.type("help")
        vm.wait('KOS64: desktop: answer "commands: help, pci, disks, cpus, clear"', 20, mark)
        assert 'KOS64: desktop: line "help"' in vm.log()[mark:]
        time.sleep(0.3)
        _, _, at = vm.screen()
        text_help = count(at, *body, TEXT)
        assert text_help > text_before + 300, f"the answer is not on the screen ({text_before} -> {text_help})"
        if full:
            mark = len(vm.log())
            vm.type("disks")
            vm.wait("writes\"", 20, mark)
            time.sleep(1)
            out = vm.log()[mark:]
            assert out.count("test disk") == 2 and out.count("read-only") == 2, out
            assert re.search(r"answer \"\S+ 2048 sectors, test disk, \d+ reads, 1 writes\"", out), out

        # The mouse: moves, the pixels under the pointer restored
        mark = len(vm.log())
        vm.move(100, 50)
        vm.wait(f"KOS64: desktop: pointer at ({px + 100}, {py + 50})", 20, mark)
        time.sleep(0.3)
        _, _, at = vm.screen()
        assert at(px + 101, py + 52) == POINTER and at(px + 100, py + 50) == EDGE, "the pointer did not move"
        assert at(px + 1, py + 2) != POINTER, "the old pointer left a trace"
        # A click outside the window, then inside
        tx, ty = 20, wy + wh + 40
        mark = len(vm.log())
        vm.move(tx - (px + 100), ty - (py + 50))
        vm.wait(f"KOS64: desktop: pointer at ({tx}, {ty})", 20, mark)
        vm.click()
        vm.wait(f"KOS64: desktop: click at ({tx}, {ty}): window inactive", 20, mark)
        time.sleep(0.3)
        _, _, at = vm.screen()
        assert at(wx + ww - 3, wy + 2) == TITLE_INACTIVE, "the title did not show the click"
        mark = len(vm.log())
        vm.move(wx + 100 - tx, wy + 100 - ty)
        vm.wait(f"KOS64: desktop: pointer at ({wx + 100}, {wy + 100})", 20, mark)
        vm.click()
        vm.wait(f"KOS64: desktop: click at ({wx + 100}, {wy + 100}): window active", 20, mark)
        time.sleep(0.3)
        _, _, at = vm.screen()
        assert at(wx + ww - 3, wy + 2) == TITLE_ACTIVE, "the title did not show the second click"
        final = vm.log()
        assert "KOS64: kernel panic" not in final and "KOS64: halted" not in final
    finally:
        vm.close()

    # The disks: only the test disk's scratch sector changed, to the nonce
    after = {k: p.read_bytes() for k, p in disks.items()}
    assert after["foreign"] == before["foreign"], "the foreign disk was written"
    assert after["locked"] == before["locked"], "the test disk that allows no writes was written"
    t0, t1 = before["test"], after["test"]
    changed = sorted({i // SECTOR for i in range(len(t0)) if t0[i] != t1[i]})
    assert changed == [100], f"sectors changed on the test disk: {changed}"
    scratch = t1[100 * SECTOR:101 * SECTOR]
    value = int(nonce.group(2), 16)
    assert scratch[:16] == b"KOS64 SCRATCH   " and struct.unpack_from("<Q", scratch, 16)[0] == value, \
        "the scratch sector does not hold the kernel's nonce"
    return (f"{pci.group(1)} PCI functions ({above} BARs above 4 GiB), 4 virtio disks, desktop {w}x{h}, "
            f"keys and mouse seen on the screen, only sector 100 of the test disk written (nonce {nonce.group(2)})")


def main() -> int:
    if len(sys.argv) != 6:
        print(__doc__)
        return 2
    kernel, grub_dir, cfg, code, nvars = (Path(a).resolve() for a in sys.argv[1:])
    for path, what in ((kernel, "kernel"), (cfg, "grub.cfg"), (code, "OVMF code"), (nvars, "OVMF vars")):
        if not path.is_file():
            print(f"{what} not found: {path} (Debian/Ubuntu: ovmf)")
            return 2
    if not shutil.which("qemu-system-x86_64"):
        print("qemu-system-x86_64 not found (Debian/Ubuntu: qemu-system-x86)")
        return 2
    with tempfile.TemporaryDirectory(prefix="kos-x64-desktop-") as raw:
        work = Path(raw)
        img = build_image(kernel, grub_dir, cfg, "", work / "boot.img")
        for machine, smp, full in (("q35", 4, True), ("pc", 1, False)):
            summary = run(work, img, (code, nvars), machine, smp, full)
            print(f"OVMF {machine}, {smp} vCPU: {summary}: PASS", flush=True)
            arch_matrix.record("x86_64", "uefi", smp, "desktop", True, f"{machine}: {summary}"[:200])
    print("x86-64 base drivers and desktop under OVMF: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
