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

Interrupts and the clock (#384): every boot starts the PIT (100 Hz) and the
local APIC timer, both must count the same 50 ticks; a Ring 3 program takes
10 timer interrupts and ends by its own fault (the user route), the kernel
goes on and the clock keeps advancing. The self-tests are kernel panics
with a register dump: #UD (twice: the same diagnosis), #PF, and a kernel
fault in the timer handler while a program runs (still a panic, never the
user route).

Processes (#385): every boot that gets that far runs init (pid 1, Ring 3)
and what it starts from the built-in image: every init check must pass
(the ABI with bad arguments, private memory, eleven faults ended by the
kernel with their diagnosis, SSE/x87 state across preemption, wait, the
table's capacity, an orphan), init must exit with 0, every process be
reaped and every frame come back. init's output must be the same on every
boot (the context switches are repeatable in what they compute). One more
self-test: init's frame made Ring 0 must stop the kernel, never run.

ELF64 programs (#386): every process is made from a static ELF64 file.
Every boot reports the built-in files (the self-test image and the SDK's
hello64 and crash64 accepted with their segments, the ELF32 fixture refused
by name), refuses eight broken copies of hello64.elf through the SPAWN
path without taking a frame, and init checks that hello64 exits with 42,
that crash64 ends by #PF alone while a computation beside it is unharmed,
and that the ELF32 and unknown images are refused.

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
    interrupts_checked(text)


PANIC = re.compile(r"KOS64: kernel panic: kernel fault: (.*)")


def interrupts_checked(text: str) -> None:
    """The clock runs and the user-fault route ended the program."""
    ordered(text, "KOS64: interrupts: IDT 256 vectors (DPL 0), IST1 #PF, IST2 #DF, IST3 NMI, IST4 #MC",
            "KOS64: timer: PIT 99.998 Hz (divisor 11932) on vector 0x20; local APIC timer ",
            "KOS64: timer: 50 PIT ticks (500 ms), local APIC timer ")
    assert re.search(r"local APIC timer (4[5-9]|5[0-5]) ticks: agree", text), f"clocks\n{text[-1500:]}"
    if "self-test: kernel fault in the timer handler" in text:
        return                                  # that boot ends in a panic during the program
    ordered(text, "KOS64: user fault: #PF page fault (vector 14): page not present, read, Ring 3 at 0x0; RIP 0x4000",
            "(Ring 3): program terminated, the kernel goes on",
            "KOS64: user program: 10 timer interrupts taken in Ring 3",
            "KOS64: user program ended by its fault: space destroyed, every frame back",
            "KOS64: timer: still advancing after the program (")
    assert re.search(r"still advancing after the program \(1[0-2] ticks\); spurious: 0 8259, 0 APIC; unexpected vectors: 0",
                     text), f"clock after the program\n{text[-1500:]}"


PROCS_END = re.compile(r"KOS64: processes: (\d+) created, 13 ended by faults, 1 ELF file refused, \d+ system calls, \d+ context switches "
                       r"\((\d+) preemptions\); all reaped; frames in use \d+, as before: no leaks")


def processes_checked(text: str) -> list:
    """init and its children ran and ended cleanly; returns init's lines."""
    ordered(text, "KOS64: processes: 16 slots, kernel stacks of 16 KiB above guard pages; syscall gate 0x83 (DPL 3)",
            "KOS64: elf: selftest64.elf: ", "KOS64: processes: stack 64 KiB RW NX under 0x7fffffff0000",
            "init: pid 1 in Ring 3, x86-64 ABI version 1",
            "init: 50 checks passed, 0 failed", "KOS64: processes: init ended: exit code 0")
    elf_checked(text)
    init = [l.strip() for l in text.splitlines() if l.startswith("init: ")]
    assert not [l for l in init if l.endswith(": FAIL")], f"init checks failed:\n{text[-3000:]}"
    assert len(init) == 52, f"{len(init)} init lines:\n" + "\n".join(init)
    faults = re.findall(r"KOS64: process \d+: user fault: .*: ended, the kernel goes on", text)
    assert len(faults) == 13, f"{len(faults)} processes ended by faults:\n{text[-3000:]}"
    assert sum("invalid user return address: #SS" in f for f in faults) == 3
    assert sum("invalid user return control: #GP" in f for f in faults) == 1
    m = PROCS_END.search(text)
    assert m and int(m.group(1)) == 43 and int(m.group(2)) > 0, f"processes did not end cleanly\n{text[-1500:]}"
    return init


ELF_LINE = re.compile(r"KOS64: elf: (\S+): (\d+) bytes, (.*)")
ELF_SEGMENT = re.compile(r" (0x[0-9a-f]+)-(0x[0-9a-f]+) (RX|RW|R)\b")
ELF_PROBES = ("truncated inside its last segment", "truncated inside its program headers",
              "its class byte made ELF32", "its data segment moved onto its code's page",
              "its code moved to a kernel address", "its data made executable",
              "its stack note made PT_INTERP", "its entry moved past its code")


def elf_checked(text: str) -> None:
    """The built-in ELF files as the loader saw them, and its probes (#386)."""
    files = {m.group(1): m.group(3).rstrip() for m in ELF_LINE.finditer(text)}
    assert set(files) == {"selftest64.elf", "hello64.elf", "crash64.elf", "i386_fixture.elf", "elf64_hello.elf", "elf64_fault.elf"}, f"ELF files: {files}"
    assert files["i386_fixture.elf"] == "refused: an ELF32 (i386) program: x86-64 runs ELF64 only", files
    for name in ("selftest64.elf", "hello64.elf", "crash64.elf"):
        line = files[name]
        assert line.startswith("entry 0x4"), f"{name}: {line}"
        segs = [(int(a, 16), int(b, 16), p) for a, b, p in ELF_SEGMENT.findall(line)]
        assert segs and segs[0][0] == 0x400000 and segs[0][2] == "RX", f"{name}: {line}"
        assert all(a < b and not (a | b) & 0xFFF for a, b, _ in segs), f"{name}: {line}"
        assert all(b <= c for (_, b, _), (c, _, _) in zip(segs, segs[1:])), f"{name}: overlapping segments: {line}"
        assert name == "crash64.elf" or any(p == "RW" for _, _, p in segs), f"{name}: no data segment: {line}"
    for what in ELF_PROBES:
        assert re.search(r"KOS64: elf probe: hello64\.elf " + re.escape(what) + r": .*, nothing mapped: PASS", text), \
            f"loader probe {what!r} did not pass\n{text[-3000:]}"
    ordered(text, "hello64: an ELF64 program in Ring 3, argument 5, data 12",
            "init: an SDK program (hello64, its own ELF64) writes and exits with 42: PASS",
            "crash64: reading page 0 now",
            "user fault: #PF page fault (vector 14): page not present, read, Ring 3 at 0x0; RIP 0x4",
            "init: a process running beside it is not affected (same result as computed alone): PASS",
            "init: ELF64 SDK program writes and exits 37: PASS",
            "init: ELF64 program fault ends only its own process: PASS",
            "init: ELF64 process after fault has clean BSS and exits 37: PASS",
            "KOS64: elf: i386_fixture.elf: refused: an ELF32 (i386) program",
            "init: spawn of an ELF32 (i386) image: E_FORMAT, nothing runs: PASS")


def ready(text: str) -> list:
    """A boot that ran to the end: processes, then ready."""
    init = processes_checked(text)
    ordered(text, "KOS64: processes: init ended: exit code 0", READY)
    return init


def panic_block(text: str) -> list:
    """The panic's diagnosis and register dump, for comparing two boots."""
    start = text.find("KOS64: kernel panic:")
    assert start >= 0, f"no kernel panic\n{text[-1500:]}"
    block = text[start:text.find(HALTED, start)].strip().splitlines()
    assert len(block) >= 7, f"short register dump:\n{block}"
    for reg in ("RAX", "RSI", "R8", "R12", "RIP", "CR0"):
        assert any(f" {reg} 0x" in line for line in block), f"no {reg} in the dump:\n{block}"
    return [line.strip() for line in block]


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

        runs = []
        for n in range(1, 4):
            text = boot(plain, log)
            long_mode(text)
            runs.append(ready(text))
            print(f"boot {n}/3 (1 vCPU): long mode verified, {len(runs[-1]) - 2} init checks in Ring 3, ready: PASS",
                  flush=True)
        assert runs[0] == runs[1] == runs[2], "init's output differs between boots:\n" + "\n".join(
            f"{a!r} / {b!r}" for a, b in zip(runs[0], runs[1]) if a != b)
        print("processes: init's output is the same on three boots: PASS", flush=True)

        text = boot(plain, log, smp=2, mem=2048)
        long_mode(text)
        assert ready(text) == runs[0], "init's output differs with 2 vCPU and 2 GiB"
        print("boot with 2 vCPU, 2 GiB: PASS", flush=True)

        ud_iso = make_iso(kernel, "kos64.selftest=ud2", work)
        dumps = []
        for _ in range(2):
            text = boot(ud_iso, log)
            long_mode(text)
            ordered(text, "KOS64: self-test: invalid opcode",
                    "KOS64: kernel panic: kernel fault: #UD invalid opcode (vector 6): error code 0x0; RIP ", HALTED)
            rip = int(re.search(r"#UD invalid opcode \(vector 6\): error code 0x0; RIP (0x[0-9a-f]+) \(Ring 0\)", text).group(1), 16)
            assert KERNEL_HIGH[0] <= rip < KERNEL_HIGH[1], f"#UD RIP {rip:#x} is not in the (higher-half) kernel"
            assert READY not in text, "the kernel went on after #UD"
            dumps.append(panic_block(text))
        assert dumps[0][0] == dumps[1][0], f"the diagnosis differs between boots:\n{dumps[0][0]}\n{dumps[1][0]}"
        rip_line = [l for l in dumps[0] if " RIP 0x" in l]
        assert rip_line == [l for l in dumps[1] if " RIP 0x" in l], "RIP/CS/RFLAGS/SS differ between boots"
        print("#UD in the kernel: panic with registers, the same diagnosis on two boots: PASS", flush=True)

        text = boot(make_iso(kernel, "kos64.selftest=pf", work), log)
        long_mode(text)
        ordered(text, "KOS64: self-test: page fault",
                "KOS64: kernel panic: kernel fault: #PF page fault (vector 14): page not present, read, Ring 0 at 0x40000000",
                HALTED)
        panic_block(text)
        print("#PF in the empty low half: kernel panic with CR2 and registers: PASS", flush=True)

        text = boot(make_iso(kernel, "kos64.selftest=kfault-in-program", work), log)
        long_mode(text)
        ordered(text, "KOS64: self-test: kernel fault in the timer handler while a Ring 3 program runs",
                "KOS64: kernel panic: kernel fault: #PF page fault (vector 14): page not present, read, Ring 0 at 0x0",
                "(a Ring 3 program was running: not its fault, the kernel stops)", HALTED)
        assert "KOS64: user fault:" not in text, "a kernel fault went down the user route"
        panic_block(text)
        print("kernel fault while a Ring 3 program runs: kernel panic, not the user route: PASS", flush=True)

        text = boot(make_iso(kernel, "kos64.selftest=ring0-frame", work), log)
        long_mode(text)
        ordered(text, "KOS64: self-test: init's first frame changed to Ring 0",
                "KOS64: kernel panic: a process would resume with a frame that is not Ring 3; no Ring 0 fallback: "
                "RIP 0x40", " CS 0x8 ", HALTED)
        assert "init: pid 1" not in text and READY not in text, "a Ring 0 frame ran"
        print("a process frame made Ring 0: the kernel stops, the program never runs: PASS", flush=True)

        text = boot(make_iso(kernel, "kos64.selftest=nmi-in-probe", work), log)
        long_mode(text)
        ordered(text, "KOS64: self-test: NMI vector with an armed probe",
                "KOS64: kernel panic: fatal: NMI (vector 2)", HALTED)
        assert READY not in text and "fatal probe resumed" not in text
        panic_block(text)
        print("NMI vector with armed probe: fatal, never resumed: PASS", flush=True)

        text = boot(plain, log, cpu="qemu64,+smep,+smap")
        long_mode(text)
        ordered(text, "KOS64: vm: NX yes, global pages yes, SMEP yes, SMAP yes",
                "KOS64: vm probe Ring 0 reads a user page (SMAP): #PF error 0x1 CR2 0x600000 (Ring 0): PASS",
                "KOS64: vm probe Ring 0 executes a user page (SMEP): #PF error 0x11 CR2 0x400000 (Ring 0): PASS")
        assert ready(text) == runs[0], "init's output differs with SMEP and SMAP"
        print(f"SMEP+SMAP CPU: Ring 0 kept off user pages, {vm_checked(text)} probes: PASS", flush=True)

        text = boot(plain, log, cpu="qemu64,-nx")
        long_mode(text)
        ordered(text, "KOS64: vm: NX no", "data RW (no NX on this CPU: data executable)",
                "Ring 0 executes kernel data: no NX on this CPU: it runs, as reported: PASS")
        assert ready(text) == runs[0], "init's output differs without NX"
        assert "(NX)" not in text, "an NX probe ran on a CPU without NX"
        print(f"CPU without NX: not claimed, {vm_checked(text)} probes: PASS", flush=True)

        text = boot(plain, log, cpu="qemu32")
        ordered(text, STAGE32, "KOS64: error: this CPU has no long mode (x86-64); use the i386 build", HALTED)
        assert STAGE64 not in text, "a CPU without long mode reached the 64-bit stage"
        print("CPU without long mode: refused with a message: PASS", flush=True)

        mods = [("first.mod", 12288), ("second.mod", 70000)]
        text = boot(make_iso(kernel, "", work, mods), log, mem=5 * 1024)
        long_mode(text)
        ready(text)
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
