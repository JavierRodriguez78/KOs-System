# Architecture profiles: i386 and x86-64 (#379)

First step of the x86-64 port (tracker #378). KOs-System stays one source
tree with two native builds; x86-64 is added, i386 is not replaced.

## Choosing the architecture

| | i386 (default) | x86-64 |
|---|---|---|
| Configure | `cmake -S . -B build` | `cmake -S . -B build-x86_64 -DKOS_ARCH=x86_64` |
| Preset | `--preset i386` | `--preset x86_64` (build preset `x86_64-kernel`) |
| Kernel | `build/mykernel.bin` | `build-x86_64/x86_64/kos-x86_64.elf` |
| ELF | ELF32, Intel 80386 | ELF64, Advanced Micro Devices X86-64 |
| Targets | all of today's (`iso`, `diskimg`, tests…) | `kernel64` (default), `check-arch`, `iso` (BIOS test ISO), `boot-test`, `efi-image` (UEFI disk), `uefi-boot-test`, `vm64_tests`, `interrupts64_tests`, `process64_tests`, `elf64_tests`, `smp64_tests` |

`cmake --build DIR --target check-arch` checks with `readelf -h` (or the ELF
header itself when readelf is missing) that the profile's artefacts have the
profile's class and machine: on i386 the kernel and a Ring 3 program, on
x86-64 the kernel.

## What a profile is

`kernel/cmake/arch/profile.cmake` reads `KOS_ARCH` and includes
`kernel/cmake/arch/<arch>.cmake`, which sets:

| Variable | i386 | x86-64 |
|---|---|---|
| `KOS_ARCH_C_FLAGS` | `-m32 -march=i386 -mno-sse -mno-mmx -mno-sse2` | `-m64 -march=x86-64 -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mno-80387 -fno-pic -fno-pie` |
| `KOS_ARCH_ASM_FLAGS` | `-m32` | `-m64` |
| `KOS_ARCH_LD_EMULATION` | `elf_i386` | `elf_x86_64` |
| `KOS_ARCH_LDSCRIPT` | `kernel/linker.ld` | `kernel/arch/x86_64/linker.ld` |
| `KOS_ARCH_SUBDIR` | `kernel/cmake` | `kernel/cmake/x86_64` |

The i386 build takes its global flags, its kernel flags, its linker
emulation and its linker script from the profile; the commands it runs are
the same as before. Its Ring 3 programs keep their own `-m32` and
`user/user_i386.ld`: they are i386 programs whatever the kernel. The x86-64
programs have their own SDK (#386, [x86_64-elf.md](x86_64-elf.md)); the
base applications move to it with #389.

The x86-64 kernel has no red zone (an interrupt would overwrite it) and, as
on i386, no SSE or x87 in kernel code. It is linked at 1 MiB with the small
code model; the higher-half layout and `-mcmodel=kernel` come with #380/#383.

## Keeping artefacts apart

- A build directory remembers its architecture. Configuring it again with
  another `KOS_ARCH` stops with a message naming the directory to use
  instead.
- The x86-64 build writes only inside its build directory. The i386 build
  also copies into the source tree (`kernel/mykernel.bin`, `disk/bin/*.elf`,
  `output/mykernel.iso`, `disk.img`), as it always has; those paths belong
  to i386 alone, so the two profiles never overwrite each other.
- CI builds keep a separate ccache namespace per build directory name.

## Toolchain diagnostics

Before any target exists, the profile compiles a probe with its flags and
asks `ld -V` for its emulation. Missing 32-bit multilib, a compiler without
`-m64` or a linker without `elf_x86_64` stops the configuration with the
flags tried and the packages to install, instead of a compiler error later.
An unknown `KOS_ARCH` is refused with the list of known ones.

A cross toolchain is chosen as usual:
`-DCMAKE_C_COMPILER=x86_64-elf-gcc -DCMAKE_CXX_COMPILER=x86_64-elf-g++ -DCMAKE_LINKER=x86_64-elf-ld`.

## The x86-64 tree today

`kernel/arch/x86_64/` holds the entry (`boot/entry.S`), the diagnostic traps
(`boot/traps.S`), the C entry (`kernel64.c`), the COM1 console
(`serial64.h`) and the linker script. The kernel links common code (the
kernel's `lib/libc/string.c`, built unchanged for both architectures). It
boots to long mode from a BIOS GRUB ([x86_64-boot.md](x86_64-boot.md), #380);
and from a UEFI disk image in OVMF ([x86_64-uefi.md](x86_64-uefi.md), #382), then runs in its own higher-half address space ([x86_64-vm.md](x86_64-vm.md), #383) with interrupts and a clock ([x86_64-interrupts.md](x86_64-interrupts.md), #384), and runs Ring 3 processes through a versioned syscall ABI ([x86_64-processes.md](x86_64-processes.md), #385). Its base drivers (PCI with 64-bit BARs, virtio-blk with per-device DMA masks, PS/2 input) and a first desktop on the firmware's framebuffer are in [x86_64-drivers.md](x86_64-drivers.md) (#388). From the UEFI image's KOS64DATA partition it runs a shell, the file commands and a Ring 3 window, all ELF64 built from the i386 sources ([x86_64-apps.md](x86_64-apps.md), #389). The targets the x86-64 build does not have (`diskimg`, `kcc`: KCC emits i386 only)
say why when called. The CI checks both profiles level by level (compiles, boots, Ring 3, desktop, apps) per firmware and vCPU count: [arch-matrix.md](arch-matrix.md) (#390).

Out of scope here, as in #378: ARM, ELF32 programs on the x86-64 kernel.
