#!/usr/bin/env python3
"""The x86-64 kernel boots to long mode in QEMU (#380).

Builds a BIOS GRUB ISO around the kernel for each case (the command line
selects a self-test) and boots it in qemu-system-x86_64, serial on a file:

  boot x3      1 vCPU, 256 MiB, three boots in a row: the 32-bit stage, the
               64-bit stage and the "long mode verified" marker with EFER.LMA,
               paging and PAE set and the 64-bit code segment, then "ready";
  2 vCPU       the same with 2 vCPUs and 2 GiB;
  #UD, #PF     an exception after the marker is diagnosed (vector, RIP, CR2)
               instead of a triple fault;
  no LM        a 32-bit CPU (qemu32) is refused with a message, before any
               switch to long mode;
  5 GiB + mods the boot information contract (#381): RAM above 4 GiB kept in
               the map, two GRUB modules reserved, early frames all usable.

Every boot must also report firmware BIOS (no EFI tags, #330); the UEFI
image is tested by x64_uefi_boot_test.py (#382).

Virtual memory (#383): every boot builds the kernel's own address space and
runs its probes (page 0, the dropped identity map, WP on text/rodata, NX,
non-canonical, MMIO guard, stack guard, a Ring 3 program against the kernel,
no leaked frame); all must pass. Two more CPUs:
  SMEP+SMAP    qemu64,+smep,+smap: Ring 0 cannot read or run user pages;
  no NX        qemu64,-nx: no NX bit written, data reported executable.

QEMU runs with -no-reboot, so a triple fault ends it early and fails the case.

usage: x64_boot_test.py KERNEL_ELF
"""
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
GRUB_CFG = """serial --unit=0 --speed=115200
terminal_input serial console
terminal_output serial console
set timeout=0
set default=0
set gfxpayload=text
menuentry "KOs x86-64 test" {{
    multiboot2 /boot/kos-x86_64.elf {cmdline}
{modules}    boot
}}
"""
STAGE32 = "KOS64: boot stage 32-bit"
STAGE64 = "KOS64: stage 64-bit entered"
VERIFIED = re.compile(r"KOS64: long mode verified: EFER (0x[0-9a-f]+) CR0 (0x[0-9a-f]+) CR4 (0x[0-9a-f]+) CS 0x8")
READY = "KOS64: kernel ready (long mode); halting"
BOOT_INFO = re.compile(r"KOS64: boot information v1: Multiboot2, firmware map, status valid; (\d+) ranges, usable (\d+) MiB")
MAP = re.compile(r"KOS64: map (0x[0-9a-f]+)-(0x[0-9a-f]+) ([a-zA-Z0-9 ]+)")
FRAMES = "taken below 1 GiB"
VM_PASSED = re.compile(r"KOS64: vm: all (\d+) probes passed")
DIRECT = re.compile(r"KOS64: vm: direct map 0xffff800000000000: (\d+) RAM ranges, (\d+) MiB")
KERNEL_HIGH = (0xFFFFFFFF80100000, 0xFFFFFFFF80200000)
HALTED = "KOS64: halted"


def make_iso(kernel: Path, cmdline: str, work: Path, modules=()) -> Path:
    root = work / f"iso-{abs(hash((cmdline, tuple(modules))))}"
    (root / "boot" / "grub").mkdir(parents=True)
    shutil.copy(kernel, root / "boot" / "kos-x86_64.elf")
    lines = ""
    for name, size in modules:
        (root / "boot" / name).write_bytes(bytes(range(256)) * (size // 256))
        lines += f"    module2 /boot/{name} {name}\n"
    (root / "boot" / "grub" / "grub.cfg").write_text(GRUB_CFG.format(cmdline=cmdline, modules=lines))
    iso = work / f"{root.name}.iso"
    subprocess.run(["grub-mkrescue", f"--output={iso}", str(root)], check=True,
                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return iso


def boot(iso: Path, log: Path, cpu: str = "qemu64", smp: int = 1, mem: int = 256, limit: float = 60) -> str:
    log.unlink(missing_ok=True)
    cmd = ["qemu-system-x86_64", "-accel", "tcg", "-cpu", cpu, "-smp", str(smp), "-m", str(mem),
           "-boot", "d", "-cdrom", str(iso), "-display", "none", "-monitor", "none",
           "-serial", f"file:{log}", "-no-reboot"]
    vm = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    end = time.monotonic() + limit
    text = ""
    try:
        while time.monotonic() < end:
            text = log.read_bytes().decode(errors="replace") if log.exists() else ""
            if READY in text or HALTED in text:
                time.sleep(0.3)                    # the rest of the line
                return log.read_bytes().decode(errors="replace")
            if vm.poll() is not None:
                raise AssertionError(f"QEMU ended (triple fault or reset?) before a final line:\n{text[-600:]}")
            time.sleep(0.2)
        raise AssertionError(f"no final line in {limit:.0f} s:\n{text[-600:]}")
    finally:
        vm.kill()
        vm.wait()


def ordered(text: str, *needles: str) -> None:
    pos = 0
    for n in needles:
        i = text.find(n, pos)
        assert i >= 0, f"missing (or out of order): {n!r}\n{text[-800:]}"
        pos = i + len(n)


def long_mode(text: str) -> None:
    ordered(text, STAGE32, STAGE64)
    m = VERIFIED.search(text)
    assert m, f"no 'long mode verified' marker\n{text[-800:]}"
    efer, cr0, cr4 = (int(x, 16) for x in m.groups())
    assert efer & (1 << 10) and efer & (1 << 8), f"EFER {efer:#x}: LMA/LME not set"
    assert cr0 & (1 << 31) and cr0 & 1, f"CR0 {cr0:#x}: PG/PE not set"
    assert cr4 & (1 << 5), f"CR4 {cr4:#x}: PAE not set"
    assert "KOS64: error:" not in text, f"an error line:\n{text[-800:]}"
    assert BOOT_INFO.search(text), f"no valid boot information line\n{text[-800:]}"
    assert FRAMES in text and ", none reserved" in text, f"early frames not checked\n{text[-800:]}"
    assert "KOS64: firmware BIOS; Secure Boot not applicable" in text, f"no BIOS firmware signal\n{text[-800:]}"
    vm_checked(text)


def vm_checked(text: str) -> int:
    """The kernel's address space was loaded and every probe passed."""
    assert ": FAIL" not in text, f"a vm probe failed:\n{text[-1500:]}"
    assert "low half empty" in text, f"the kernel's address space was not loaded\n{text[-1500:]}"
    assert "audit of the kernel space:" in text and ", 0 user pages, 0 violations" in text, f"audit\n{text[-1500:]}"
    assert "as before it: no leaks" in text, f"the program's frames did not all come back\n{text[-1500:]}"
    for alias in ("text", "rodata"):
        prefix = f"KOS64: vm probe Ring 0 writes kernel {alias} direct alias (WP): #PF error 0x3 CR2 "
        assert any(line.startswith(prefix) and line.endswith(": PASS") for line in text.splitlines()), \
            f"kernel {alias} physical alias was not tested\n{text[-1500:]}"
    m = VM_PASSED.search(text)
    assert m, f"no 'all probes passed' line\n{text[-1500:]}"
    return int(m.group(1))


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    kernel = Path(sys.argv[1]).resolve(strict=True)
    for tool in ("qemu-system-x86_64", "grub-mkrescue"):
        if not shutil.which(tool):
            print(f"{tool} not found (Debian/Ubuntu: qemu-system-x86 grub-pc-bin xorriso)")
            return 2
    with tempfile.TemporaryDirectory(prefix="kos-x64-boot-") as raw:
        work = Path(raw)
        log = work / "serial.log"
        plain = make_iso(kernel, "", work)

        for n in range(1, 4):
            text = boot(plain, log)
            long_mode(text)
            ordered(text, READY)
            print(f"boot {n}/3 (1 vCPU): long mode verified, ready: PASS", flush=True)

        text = boot(plain, log, smp=2, mem=2048)
        long_mode(text)
        ordered(text, READY)
        print("boot with 2 vCPU, 2 GiB: PASS", flush=True)

        text = boot(make_iso(kernel, "kos64.selftest=ud2", work), log)
        long_mode(text)
        ordered(text, "KOS64: self-test: invalid opcode", "KOS64: exception 6 (#UD invalid opcode)", HALTED)
        rip = int(re.search(r"exception 6 .* at RIP (0x[0-9a-f]+)", text).group(1), 16)
        assert KERNEL_HIGH[0] <= rip < KERNEL_HIGH[1], f"#UD RIP {rip:#x} is not in the (higher-half) kernel"
        assert READY not in text, "the kernel went on after #UD"
        print("#UD after the marker: diagnosed and halted: PASS", flush=True)

        text = boot(make_iso(kernel, "kos64.selftest=pf", work), log)
        long_mode(text)
        ordered(text, "KOS64: self-test: page fault", "KOS64: exception 14 (#PF page fault)", "CR2 0x40000000", HALTED)
        print("#PF in the empty low half: diagnosed with CR2 and halted: PASS", flush=True)

        text = boot(plain, log, cpu="qemu64,+smep,+smap")
        long_mode(text)
        ordered(text, "KOS64: vm: NX yes, global pages yes, SMEP yes, SMAP yes",
                "KOS64: vm probe Ring 0 reads a user page (SMAP): #PF error 0x1 CR2 0x600000 (Ring 0): PASS",
                "KOS64: vm probe Ring 0 executes a user page (SMEP): #PF error 0x11 CR2 0x400000 (Ring 0): PASS", READY)
        print(f"SMEP+SMAP CPU: Ring 0 kept off user pages, {vm_checked(text)} probes: PASS", flush=True)

        text = boot(plain, log, cpu="qemu64,-nx")
        long_mode(text)
        ordered(text, "KOS64: vm: NX no", "data RW (no NX on this CPU: data executable)",
                "Ring 0 executes kernel data: no NX on this CPU: it runs, as reported: PASS", READY)
        assert "(NX)" not in text, "an NX probe ran on a CPU without NX"
        print(f"CPU without NX: not claimed, {vm_checked(text)} probes: PASS", flush=True)

        text = boot(plain, log, cpu="qemu32")
        ordered(text, STAGE32, "KOS64: error: this CPU has no long mode (x86-64); use the i386 build", HALTED)
        assert STAGE64 not in text, "a CPU without long mode reached the 64-bit stage"
        print("CPU without long mode: refused with a message: PASS", flush=True)

        mods = [("first.mod", 12288), ("second.mod", 70000)]
        text = boot(make_iso(kernel, "", work, mods), log, mem=5 * 1024)
        long_mode(text)
        ordered(text, READY)
        ranges = [(int(a, 16), int(b, 16), t.strip()) for a, b, t in MAP.findall(text)]
        assert any(t == "usable" and a >= 1 << 32 for a, b, t in ranges), f"no usable RAM above 4 GiB:\n{text}"
        assert any(t == "kernel" and a == 0x100000 for a, b, t in ranges), "the kernel image is not reserved"
        for name, size in mods:
            m = re.search(r"KOS64: module (0x[0-9a-f]+)-(0x[0-9a-f]+) \"" + re.escape(name) + '"', text)
            assert m, f"module {name} not listed:\n{text}"
            first, end = int(m.group(1), 16), int(m.group(2), 16)
            assert end - first == size // 256 * 256, f"module {name}: {end - first} bytes"
            # adjacent modules merge into one "module" range: check coverage
            assert any(t == "module" and a <= first and end <= b for a, b, t in ranges), f"{name} not reserved:\n{text}"
        for (a, b, _), (c, d, _) in zip(ranges, ranges[1:]):
            assert b <= c, f"map not sorted and disjoint at {b:#x} / {c:#x}"
        usable_mib = int(BOOT_INFO.search(text).group(2))
        assert usable_mib > 4 * 1024, f"only {usable_mib} MiB usable with 5 GiB"
        direct = DIRECT.search(text)
        assert direct and int(direct.group(2)) > 4 * 1024, f"the direct map does not reach above 4 GiB\n{text[-1500:]}"
        print(f"5 GiB and 2 modules: RAM above 4 GiB kept, modules and kernel reserved, {usable_mib} MiB usable: PASS",
              flush=True)

    print("x86-64 boot in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
