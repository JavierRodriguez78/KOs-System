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

Several CPUs (#387): every boot reads the MADT through the loader's ACPI
RSDP and reports each processor; with more than one vCPU each AP must
report every stage itself (the trampoline reached, long mode in the
kernel's space, its own APIC id read back, its own timer ticking), then run
Ring 3 processes: init's eight workers must see Ring 3 run on every CPU
online, each keeping its own page while the others write theirs, and the
kernel must have had as many processes in Ring 3 at once as CPUs. init's
output must be the same with 1, 2 and 4 vCPUs. The matrix: 1 vCPU (x3),
2 vCPU / 2 GiB, 4 vCPU (x2), 4 vCPU with SMEP+SMAP, 2 vCPU without NX,
4 vCPU with 5 GiB, and a kernel fault in an AP's timer handler: a panic on
that CPU with the others stopped by an NMI.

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
sys.path.insert(0, str(Path(__file__).resolve().parent))
import arch_matrix  # noqa: E402  (CI evidence, #390)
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


BOOTS = [0]


def boot(iso: Path, log: Path, cpu: str = "qemu64", smp: int = 1, mem: int = 256, limit: float = 60) -> str:
    try:
        return _boot(iso, log, cpu, smp, mem, limit)
    finally:
        BOOTS[0] += 1
        arch_matrix.keep_serial(log, f"x86_64-bios-{BOOTS[0]:02d}-{smp}cpu-{mem}m-{cpu.split(',')[0]}")


def _boot(iso: Path, log: Path, cpu: str, smp: int, mem: int, limit: float) -> str:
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
    ordered(text, "KOS64: processes: 16 slots, kernel stacks of 32 KiB above guard pages; syscall gate 0x83 (DPL 3)",
            "KOS64: elf: selftest64.elf: ", "KOS64: processes: stack 64 KiB RW NX under 0x7fffffff0000",
            "init: pid 1 in Ring 3, x86-64 ABI version 1",
            "init: 53 checks passed, 0 failed", "KOS64: processes: init ended: exit code 0")
    elf_checked(text)
    init = [l.strip() for l in text.splitlines() if l.startswith("init: ")]
    assert not [l for l in init if l.endswith(": FAIL")], f"init checks failed:\n{text[-3000:]}"
    assert len(init) == 55, f"{len(init)} init lines:\n" + "\n".join(init)
    faults = re.findall(r"KOS64: process \d+: user fault: .*: ended, the kernel goes on", text)
    assert len(faults) == 13, f"{len(faults)} processes ended by faults:\n{text[-3000:]}"
    assert sum("invalid user return address: #SS" in f for f in faults) == 3
    assert sum("invalid user return control: #GP" in f for f in faults) == 1
    m = PROCS_END.search(text)
    assert m and int(m.group(1)) == 51 and int(m.group(2)) > 0, f"processes did not end cleanly\n{text[-1500:]}"
    ordered(text, "init: CPU_INFO: a CPU among those online; with an argument: E_ARGUMENT: PASS",
            "init: eight processes at once: Ring 3 work seen from Ring 3 on every CPU online: PASS",
            "init: each kept its own page at the same address while the others wrote theirs: PASS")
    return init


SMP_STATS = re.compile(r"KOS64: smp: CPU (\d+) \(APIC (\d+)\): (\d+) processes resumed, (\d+) clock ticks in Ring 3, "
                       r"(\d+) system calls, (\d+) faults ended")
SMP_TICKS = re.compile(r"KOS64: smp: local APIC timer ticks over 10 PIT ticks:((?: CPU \d+ \d+)+)")


def smp_checked(text: str, cpus: int) -> None:
    """Every vCPU found, started and checked stage by stage, then used for
    Ring 3 work; detection alone counts for nothing (#387)."""
    listed = "1 processor listed" if cpus == 1 else f"{cpus} processors listed"
    assert re.search(r"KOS64: smp: ACPI RSDT 0x[0-9a-f]+ \(\d+ tables\), MADT 0x[0-9a-f]+ \(\d+ bytes\): " + listed +
                     r", local APIC 0xfee00000, 1 I/O APIC", text), f"MADT\n{text[-3000:]}"
    assert "KOS64: smp: MADT processor APIC 0: the boot processor (running)" in text
    for i in range(1, cpus):
        assert f"KOS64: smp: MADT processor APIC {i}: to start" in text, f"APIC {i} not planned\n{text[-3000:]}"
    if cpus == 1:
        assert "KOS64: smp: no other processor to start: 1 CPU online" in text, f"1 vCPU\n{text[-3000:]}"
        assert "trampoline at" not in text
    else:
        ordered(text, f"KOS64: smp: trampoline at 0x", f"; starting {cpus - 1} processor" + ("s" if cpus > 2 else ""),
                *[f"KOS64: smp: CPU {i} (APIC {i}): INIT and STARTUP sent, reached the trampoline, long mode in the "
                  f"kernel's space, own TSS and IST stacks, APIC id {i} read back from its own local APIC, its timer "
                  f"started: online" for i in range(1, cpus)],
                f"KOS64: smp: {cpus} CPUs online ({cpus - 1} of {cpus - 1} started), {cpus} with their own clock running")
        ticks = SMP_TICKS.search(text)
        assert ticks, f"no AP timer line\n{text[-3000:]}"
        counts = [int(n) for n in re.findall(r"CPU \d+ (\d+)", ticks.group(1))]
        assert len(counts) == cpus and all(3 <= n <= 20 for n in counts), f"AP timers: {ticks.group(0)}"
    stats = {int(m.group(1)): m for m in SMP_STATS.finditer(text)}
    assert sorted(stats) == list(range(cpus)), f"per-CPU work lines: {sorted(stats)}\n{text[-3000:]}"
    for i, m in stats.items():
        assert int(m.group(2)) == i and int(m.group(3)) > 0 and int(m.group(4)) > 0 and int(m.group(5)) > 0, \
            f"CPU {i} did no Ring 3 work: {m.group(0)}"
    assert sum(int(m.group(6)) for m in stats.values()) == 13, "faults per CPU do not add up to 13"
    most = "1 process" if cpus == 1 else f"{cpus} processes"
    assert f"KOS64: smp: {cpus} of {cpus} CPUs ran Ring 3 processes; at most {most} in Ring 3 at once" in text, \
        f"not every CPU ran processes at once\n{text[-2000:]}"
    assert "KOS64: error: smp" not in text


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


def drivers_checked(text: str) -> None:
    """#388 under SeaBIOS: PCI, PS/2 and the desktop on GRUB's VBE framebuffer;
    #389: the TSC clock, no data partition (no disk), the kernel's terminal.
    (Storage, input and the session are driven by tools/x64_desktop_test.py
    and tools/x64_apps_test.py under OVMF.)"""
    ordered(text, "KOS64: time: TSC ", " MHz, measured over 5 PIT ticks",
            "KOS64: pci: the firmware's framebuffer ", "its BARs never probed",
            "KOS64: blk: 0 virtio disks, 0 reads, 0 writes",
            "KOS64: desktop: drawn on the BIOS VBE framebuffer ", "read back: PASS",
            "KOS64: ps2: i8042 keyboard (IRQ 1, acknowledged) and mouse (IRQ 12, acknowledged) enabled",
            "KOS64: session: no KOs data partition: no programs from the disk; the terminal is the kernel's", READY)
    assert re.search(r"KOS64: pci: \d+ functions, \d+ 64-bit memory BARs \(\d+ above 4 GiB\), 0 unusable BARs", text), \
        f"PCI\n{text[-2000:]}"


def ready(text: str, cpus: int = 1) -> list:
    """A boot that ran to the end: every CPU, processes, then ready."""
    smp_checked(text, cpus)
    init = processes_checked(text)
    ordered(text, "KOS64: processes: init ended: exit code 0", READY)
    drivers_checked(text)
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
        arch_matrix.record("x86_64", "bios", 1, "boot", True, "long mode, ready line, 3 boots")
        arch_matrix.record("x86_64", "bios", 1, "ring3", True, f"{len(runs[0]) - 2} init checks, the same on 3 boots")
        assert runs[0] == runs[1] == runs[2], "init's output differs between boots:\n" + "\n".join(
            f"{a!r} / {b!r}" for a, b in zip(runs[0], runs[1]) if a != b)
        print("processes: init's output is the same on three boots: PASS", flush=True)

        text = boot(plain, log, smp=2, mem=2048)
        long_mode(text)
        assert ready(text, 2) == runs[0], "init's output differs with 2 vCPU and 2 GiB"
        print("boot with 2 vCPU, 2 GiB: both CPUs online and running Ring 3 processes at once: PASS", flush=True)
        arch_matrix.record("x86_64", "bios", 2, "boot", True, "2 GiB")
        arch_matrix.record("x86_64", "bios", 2, "ring3", True, "init checks as with 1 vCPU, 2 processes at once")

        for n in range(1, 3):
            text = boot(plain, log, smp=4)
            long_mode(text)
            assert ready(text, 4) == runs[0], "init's output differs with 4 vCPU"
            print(f"boot {n}/2 with 4 vCPU: 3 APs started stage by stage, their clocks running, Ring 3 work on all 4, "
                  f"4 processes at once, init's output as with 1 vCPU: PASS", flush=True)
        arch_matrix.record("x86_64", "bios", 4, "boot", True, "3 APs started, 2 boots")
        arch_matrix.record("x86_64", "bios", 4, "ring3", True, "init checks on all 4 CPUs, 4 processes at once")

        text = boot(make_iso(kernel, "kos64.selftest=kfault-on-ap", work), log, smp=4)
        long_mode(text)
        ordered(text, "KOS64: smp: 4 CPUs online (3 of 3 started)",
                "KOS64: self-test: kernel fault in an AP's timer handler while processes run",
                "KOS64: kernel panic: kernel fault: #PF page fault (vector 14): page not present, read, Ring 0 at 0x0",
                "KOS64:   (on CPU 3 of 4 online; the others are stopped)", "was running: not its fault, the kernel stops)",
                HALTED)
        assert text.count("KOS64: kernel panic:") == 1 and READY not in text, "more than one panic, or it went on"
        after = text[text.find("KOS64: kernel panic:"):]
        assert all(line.startswith("KOS64:") for line in after.strip().splitlines()), \
            f"another CPU wrote during the panic:\n{after}"
        assert after.rstrip().endswith(HALTED), f"output after the halt:\n{after[-500:]}"
        panic_block(text)
        print("kernel fault on an AP: panic on that CPU, the other three stopped, nothing else written: PASS", flush=True)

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

        text = boot(plain, log, cpu="qemu64,+smep,+smap", smp=4)
        long_mode(text)
        ordered(text, "KOS64: vm: NX yes, global pages yes, SMEP yes, SMAP yes",
                "KOS64: vm probe Ring 0 reads a user page (SMAP): #PF error 0x1 CR2 0x600000 (Ring 0): PASS",
                "KOS64: vm probe Ring 0 executes a user page (SMEP): #PF error 0x11 CR2 0x400000 (Ring 0): PASS")
        assert ready(text, 4) == runs[0], "init's output differs with SMEP and SMAP"
        print(f"SMEP+SMAP CPU, 4 vCPU: Ring 0 kept off user pages, {vm_checked(text)} probes: PASS", flush=True)

        text = boot(plain, log, cpu="qemu64,-nx", smp=2)
        long_mode(text)
        ordered(text, "KOS64: vm: NX no", "data RW (no NX on this CPU: data executable)",
                "Ring 0 executes kernel data: no NX on this CPU: it runs, as reported: PASS")
        assert ready(text, 2) == runs[0], "init's output differs without NX"
        assert "(NX)" not in text, "an NX probe ran on a CPU without NX"
        print(f"CPU without NX, 2 vCPU: not claimed, {vm_checked(text)} probes: PASS", flush=True)

        text = boot(plain, log, cpu="qemu32")
        ordered(text, STAGE32, "KOS64: error: this CPU has no long mode (x86-64); use the i386 build", HALTED)
        assert STAGE64 not in text, "a CPU without long mode reached the 64-bit stage"
        print("CPU without long mode: refused with a message: PASS", flush=True)

        mods = [("first.mod", 12288), ("second.mod", 70000)]
        text = boot(make_iso(kernel, "", work, mods), log, mem=5 * 1024, smp=4)
        long_mode(text)
        ready(text, 4)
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
        print(f"5 GiB, 4 vCPU and 2 modules: RAM above 4 GiB kept, modules and kernel reserved, {usable_mib} MiB usable: PASS",
              flush=True)

    print("x86-64 boot in QEMU: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
