#!/usr/bin/env python3
"""The x86-64 kernel boots from the UEFI disk image in OVMF (#382).

Builds the image with tools/x64_efi_image.py (GPT, FAT32 ESP,
EFI/BOOT/BOOTX64.EFI = GRUB x86_64-efi) and boots it in qemu-system-x86_64
with OVMF (no CSM) from pflash, the disk as the only drive, serial on a file:

  reproducible  the image built twice is byte for byte the same;
  q35 x2        256 MiB, two boots (1 vCPU, then 4): the kernel's marker, firmware UEFI from
                the loader (EFI64 system table, Boot Services ended by GRUB),
                the final map consistent with the firmware's EFI map, the ACPI
                RSDP and the GOP framebuffer, early frames all usable;
  pc, 2 vCPU    the same on the i440fx machine with 2 vCPUs and 2 GiB;
  #UD           an exception after the marker is diagnosed under UEFI too;
  BIOS          the same disk under SeaBIOS never reaches the kernel: it has
                no BIOS boot code, so a pass above came through UEFI.

Each UEFI boot also runs the virtual memory probes of #383, draws on the
GOP framebuffer through the kernel's MMIO window, and runs init and its
processes in Ring 3 (#385), made from ELF64 files (#386). Several CPUs
(#387): the MADT comes through the RSDP 2.0's XSDT; with 2 and 4 vCPUs each
AP must report itself online, its timer running, and every CPU must run
Ring 3 processes, as many at once as CPUs.

Secure Boot is not claimed: the image is unsigned and the OVMF build used
has no enrolled keys; the kernel reports it as not verified.

usage: x64_uefi_boot_test.py KERNEL_ELF GRUB_EFI_DIR GRUB_CFG OVMF_CODE OVMF_VARS
"""
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
import arch_matrix  # noqa: E402  (CI evidence, #390)
BOOTS = [0]
STAGE32 = "KOS64: boot stage 32-bit"
VERIFIED = re.compile(r"KOS64: long mode verified: EFER (0x[0-9a-f]+) CR0 (0x[0-9a-f]+) CR4 (0x[0-9a-f]+) CS 0x8")
READY = "KOS64: kernel ready (long mode); halting"
HALTED = "KOS64: halted"
BOOT_INFO = re.compile(r"KOS64: boot information v1: Multiboot2, firmware map, status valid; (\d+) ranges, usable (\d+) MiB")
FIRMWARE = re.compile(r"KOS64: firmware UEFI, EFI64 system table (0x[0-9a-f]+), boot services ended by the loader, "
                      r"EFI map (\d+) descriptors, (\d+) KiB free; Secure Boot not verified")
FINAL_MAP = re.compile(r"KOS64: final map: loader (\d+) KiB usable, EFI map (\d+) KiB free: consistent")
FRAMEBUFFER = re.compile(r"KOS64: framebuffer (0x[0-9a-f]+) (\d+)x(\d+)x(\d+)")
ACPI = re.compile(r"KOS64: ACPI RSDP 2\.0\+, XSDT (0x[0-9a-f]+)")


def build_image(kernel: Path, grub_dir: Path, cfg_template: Path, cmdline: str, out: Path) -> Path:
    cfg = out.with_suffix(".cfg")
    cfg.write_text(cfg_template.read_text().replace("@KOS64_CMDLINE@", cmdline))
    subprocess.run([sys.executable, "-B", str(TOOLS / "x64_efi_image.py"), "--kernel", str(kernel),
                    "--grub-dir", str(grub_dir), "--config", str(cfg), "--output", str(out)],
                   check=True, stdout=subprocess.DEVNULL)
    return out


def boot(img: Path, log: Path, firmware, machine="q35", smp=1, mem=256, limit=90.0, expect_end=True) -> str:
    """firmware: (code, vars template) for OVMF, or None for QEMU's SeaBIOS."""
    try:
        return _boot(img, log, firmware, machine, smp, mem, limit, expect_end)
    finally:
        BOOTS[0] += 1
        arch_matrix.keep_serial(log, f"x86_64-{'uefi' if firmware else 'seabios'}-{BOOTS[0]:02d}-{machine}-"
                                     f"{smp}cpu-{mem}m-{img.stem}")


def _boot(img: Path, log: Path, firmware, machine, smp, mem, limit, expect_end) -> str:
    log.unlink(missing_ok=True)
    cmd = ["qemu-system-x86_64", "-accel", "tcg", "-cpu", "qemu64", "-machine", machine, "-smp", str(smp),
           "-m", str(mem), "-display", "none", "-monitor", "none", "-serial", f"file:{log}", "-no-reboot",
           "-drive", f"file={img},format=raw,if=virtio,snapshot=on"]
    if firmware:
        code, vars_template = firmware
        nvram = log.with_name("vars.fd")
        shutil.copyfile(vars_template, nvram)      # fresh NVRAM: no boot entry, removable-media path
        cmd += ["-drive", f"if=pflash,format=raw,unit=0,readonly=on,file={code}",
                "-drive", f"if=pflash,format=raw,unit=1,file={nvram}"]
    vm = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    end = time.monotonic() + limit
    text = ""
    try:
        while time.monotonic() < end:
            text = log.read_bytes().decode(errors="replace") if log.exists() else ""
            if READY in text or HALTED in text:
                time.sleep(0.3)
                return log.read_bytes().decode(errors="replace")
            if vm.poll() is not None:
                raise AssertionError(f"QEMU ended (triple fault or reset?) before a final line:\n{text[-800:]}")
            time.sleep(0.2)
        if expect_end:
            raise AssertionError(f"no final line in {limit:.0f} s:\n{text[-800:]}")
        return text
    finally:
        vm.kill()
        vm.wait()


def ordered(text: str, *needles: str) -> None:
    pos = 0
    for n in needles:
        i = text.find(n, pos)
        assert i >= 0, f"missing (or out of order): {n!r}\n{text[-1200:]}"
        pos = i + len(n)


def smp_ran(text: str, cpus: int) -> None:
    """#387: through the XSDT, every AP online and every CPU used"""
    listed = "1 processor listed" if cpus == 1 else f"{cpus} processors listed"
    assert re.search(r"KOS64: smp: ACPI XSDT 0x[0-9a-f]+ \(\d+ tables\), MADT 0x[0-9a-f]+ \(\d+ bytes\): " + listed, text), \
        f"MADT through the XSDT\n{text[-2000:]}"
    if cpus > 1:
        for i in range(1, cpus):
            assert re.search(rf"KOS64: smp: CPU {i} \(APIC {i}\): INIT and STARTUP sent, reached the trampoline, .*"
                             rf"APIC id {i} read back from its own local APIC, its timer started: online", text), \
                f"CPU {i} not online\n{text[-2000:]}"
        assert f"KOS64: smp: {cpus} CPUs online ({cpus - 1} of {cpus - 1} started), {cpus} with their own clock running" in text
    most = "1 process" if cpus == 1 else f"{cpus} processes"
    assert f"KOS64: smp: {cpus} of {cpus} CPUs ran Ring 3 processes; at most {most} in Ring 3 at once" in text, \
        f"not every CPU ran processes\n{text[-2000:]}"


def uefi_boot(text: str, cpus: int = 1) -> str:
    """Checks a whole UEFI boot; returns a one-line summary."""
    ordered(text, STAGE32, "KOS64: stage 64-bit entered")
    m = VERIFIED.search(text)
    assert m, f"no 'long mode verified' marker\n{text[-1200:]}"
    assert int(m.group(1), 16) & (1 << 10), "EFER.LMA not set"
    assert "KOS64: error:" not in text, f"an error line:\n{text[-1200:]}"
    info = BOOT_INFO.search(text)
    assert info, f"no valid boot information\n{text[-1200:]}"
    fw = FIRMWARE.search(text)
    assert fw, f"no UEFI firmware line (EFI64 table, boot services ended)\n{text[-1200:]}"
    final = FINAL_MAP.search(text)
    assert final and final.group(1) == final.group(2), f"final map not consistent with the EFI map\n{text[-1200:]}"
    fb = FRAMEBUFFER.search(text)
    assert fb and int(fb.group(2)) >= 640 and int(fb.group(4)) == 32, f"no GOP framebuffer\n{text[-1200:]}"
    assert ACPI.search(text), f"no ACPI RSDP 2.0 from the loader\n{text[-1200:]}"
    assert ", none reserved" in text, f"early frames not checked\n{text[-1200:]}"
    # #383: the kernel's own space, every probe, and the GOP framebuffer
    # drawn through the MMIO window
    assert ": FAIL" not in text and "low half empty" in text, f"vm\n{text[-1500:]}"
    assert "KOS64: vm probe framebuffer drawn and read back: 8 rows through the MMIO window: PASS" in text, \
        f"framebuffer not drawn\n{text[-1500:]}"
    for alias in ("text", "rodata"):
        prefix = f"KOS64: vm probe Ring 0 writes kernel {alias} direct alias (WP): #PF error 0x3 CR2 "
        assert any(line.startswith(prefix) and line.endswith(": PASS") for line in text.splitlines()), \
            f"kernel {alias} physical alias was not tested\n{text[-1500:]}"
    probes = re.search(r"KOS64: vm: all (\d+) probes passed", text)
    assert probes, f"vm probes did not all pass\n{text[-1500:]}"
    # #384: both clocks, and a Ring 3 program ended by the user-fault route
    assert re.search(r"local APIC timer (4[5-9]|5[0-5]) ticks: agree", text), f"clocks\n{text[-1500:]}"
    ordered(text, "(Ring 3): program terminated, the kernel goes on",
            "KOS64: user program: 10 timer interrupts taken in Ring 3",
            "KOS64: user program ended by its fault: space destroyed, every frame back",
            "KOS64: timer: still advancing after the program")
    # #385: init and its children in Ring 3, every check, all reaped (a
    # self-test panic before them ends the boot earlier)
    if "KOS64: self-test:" not in text:
        smp_ran(text, cpus)
        processes_ran(text)
    return (f"{info.group(2)} MiB usable, EFI map {fw.group(2)} descriptors, "
            f"framebuffer {fb.group(2)}x{fb.group(3)} drawn, {probes.group(1)} vm probes")


def processes_ran(text: str) -> None:
    ordered(text, "KOS64: elf: i386_fixture.elf: 4", "init: pid 1 in Ring 3, x86-64 ABI version 1",
            "init: an SDK program (hello64, its own ELF64) writes and exits with 42: PASS",
            "init: an SDK program that reads page 0 ends by #PF (error 0x4, CR2 0x0), alone: PASS",
            "init: ELF64 SDK program writes and exits 37: PASS",
            "init: ELF64 program fault ends only its own process: PASS",
            "init: ELF64 process after fault has clean BSS and exits 37: PASS",
            "init: eight processes at once: Ring 3 work seen from Ring 3 on every CPU online: PASS",
            "init: each kept its own page at the same address while the others wrote theirs: PASS",
            "init: 53 checks passed, 0 failed", "KOS64: processes: init ended: exit code 0")
    assert text.count("nothing mapped: PASS") == 8, f"ELF loader probes\n{text[-3000:]}"
    assert text.count("invalid user return address: #SS: ended, the kernel goes on") == 3
    assert text.count("invalid user return control: #GP: ended, the kernel goes on") == 1
    assert "as before: no leaks" in text.split("KOS64: processes: init ended")[1], f"processes\n{text[-1500:]}"


def main() -> int:
    if len(sys.argv) != 6:
        print(__doc__)
        return 2
    kernel, grub_dir, cfg, code, nvars = (Path(a).resolve() for a in sys.argv[1:])
    for path, what in ((kernel, "kernel"), (cfg, "grub.cfg"), (code, "OVMF code"), (nvars, "OVMF vars")):
        if not path.is_file():
            print(f"{what} not found: {path} (Debian/Ubuntu: ovmf)")
            return 2
    for tool, package in (("qemu-system-x86_64", "qemu-system-x86"), ("grub-mkimage", "grub-common"),
                          ("mkfs.fat", "dosfstools"), ("mcopy", "mtools")):
        if not shutil.which(tool):
            print(f"{tool} not found (Debian/Ubuntu: {package})")
            return 2
    ovmf = (code, nvars)
    with tempfile.TemporaryDirectory(prefix="kos-x64-uefi-") as raw:
        work = Path(raw)
        log = work / "serial.log"
        img = build_image(kernel, grub_dir, cfg, "", work / "plain.img")
        again = build_image(kernel, grub_dir, cfg, "", work / "again.img")
        digest = hashlib.sha256(img.read_bytes()).hexdigest()
        assert digest == hashlib.sha256(again.read_bytes()).hexdigest(), "the image is not reproducible"
        assert img.read_bytes()[:440] == bytes(440), "the protective MBR has boot code"
        print(f"image: GPT + FAT32 ESP, reproducible (sha256 {digest[:16]}...), no BIOS boot code: PASS", flush=True)

        for n, cpus in ((1, 1), (2, 4)):
            text = boot(img, log, ovmf, smp=cpus)
            ordered(text, READY)
            summary = uefi_boot(text, cpus)
            print(f"OVMF q35 boot {n}/2, {cpus} vCPU: {summary}: PASS", flush=True)
            arch_matrix.record("x86_64", "uefi", cpus, "boot", True, f"q35: {summary}")
            arch_matrix.record("x86_64", "uefi", cpus, "ring3", True, "init: 53 checks, all reaped, no leaks")

        text = boot(img, log, ovmf, machine="pc", smp=2, mem=2048)
        ordered(text, READY)
        summary = uefi_boot(text, 2)
        print(f"OVMF pc, 2 vCPU, 2 GiB: {summary}: PASS", flush=True)
        arch_matrix.record("x86_64", "uefi", 2, "boot", True, f"pc, 2 GiB: {summary}")
        arch_matrix.record("x86_64", "uefi", 2, "ring3", True, "init: 53 checks, all reaped, no leaks")

        text = boot(build_image(kernel, grub_dir, cfg, "kos64.selftest=ud2", work / "ud.img"), log, ovmf)
        uefi_boot(text)
        ordered(text, "KOS64: self-test: invalid opcode",
                "KOS64: kernel panic: kernel fault: #UD invalid opcode (vector 6)", HALTED)
        assert READY not in text, "the kernel went on after #UD"
        print("#UD under UEFI: diagnosed and halted: PASS", flush=True)

        text = boot(build_image(kernel, grub_dir, cfg, "kos64.selftest=nmi-in-probe", work / "nmi.img"), log, ovmf)
        uefi_boot(text)
        ordered(text, "KOS64: self-test: NMI vector with an armed probe",
                "KOS64: kernel panic: fatal: NMI (vector 2)", HALTED)
        assert READY not in text and "fatal probe resumed" not in text
        print("NMI vector with armed probe under UEFI: fatal, never resumed: PASS", flush=True)

        text = boot(img, log, None, limit=15, expect_end=False)
        assert STAGE32 not in text and "KOS64" not in text, f"the disk booted under SeaBIOS:\n{text[-600:]}"
        print("same disk under SeaBIOS: no kernel (UEFI-only image): PASS", flush=True)

    print("x86-64 UEFI boot in OVMF: PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
