# Static ELF64 user loader and minimal SDK (#386)

Tracker #378; depends on #385. The kernel now accepts native static ELF64
files into the same Ring 3 process table, guarded stacks, address spaces
and versioned syscall ABI as the built-in process probes. It does not use
an ELF32 or compatibility executor.

## Loader and authority

`kernel/include/process/elf64_loader.hpp` separates validation from
mapping:

- The immutable, bounded file (maximum 2 MiB) is parsed bytewise as
  little-endian ELF64, SysV ABI 0, ET_EXEC, EM_X86_64 with version 1.
  ELF32 is explicitly rejected as WrongClass. Unknown class, machine,
  ABI, type, header layout and version are rejected; section headers are
  never used as mapping authority.
- At most 16 program headers of the exact ELF64 size; the header table
  and every file range must fit. Only PT_LOAD, PT_NULL and a single
  non-executable PT_GNU_STACK metadata record are understood. No dynamic
  interpreter, relocations, PT_TLS or executable stack.
- PT_LOAD addresses and offsets are page aligned and congruent. Segments
  must fit the user half below the unmapped guard, have nonzero memory
  size, file size no larger than memory size, no rounded-page overlaps
  and at most 4 MiB total mapped memory. Flags must request read and may
  request write or execute but never both. The entry must be inside
  executable **file-backed** data, not BSS/padding. p_paddr and section
  metadata cannot grant physical memory access.
- Only a fully validated plan is accepted. MapFresh creates distinct
  owned pages with RX or RW/NX (NX only enforced when available) and
  zeroes all memory. Copy is through the physical alias, never a user
  virtual address. On failure, this loader rolls back its mappings and
  process creation destroys the inactive space and releases the slot.
- The process uses the checked supervisor-only shared kernel half,
  64 KiB user stack above an unmapped guard and existing guarded kernel
  stack. No Ring 0 fallback, additional syscall or filesystem permission
  is introduced.

At this stage the boot kernel embeds two complete, immutable ELF64
fixtures (not flattened binaries), identified by registered SPAWN IDs
`KOS64_PROG_ELF_HELLO` and `KOS64_PROG_ELF_FAULT`. The built-in
flat self-test remains unchanged in scope; no arbitrary image can be
supplied by Ring 3. ELF file access/launch and normal applications follow
the x64 filesystem, base drivers and SDK work (#388/#389); do not claim
Linux executable compatibility.

## Build and SDK

`kernel/arch/x86_64/user/crt0_elf64.S` accepts the process spawn argument
in RSI, passes it as the first SysV argument in RDI to `main(uint64_t)`,
aligns the stack, then returns the low eight bits of main's return value
through EXIT. `kos/user_sdk64.h` and `libkos64.a` expose bounded write and
yield wrappers over the existing `kos/user_syscall64.h` ABI (int 0x83).
No hosted libc, Linux syscall ABI, dynamic linker or KCC support is claimed.

Build separately from i386:

```sh
cmake -S . -B build-x86_64 -DKOS_ARCH=x86_64
cmake --build build-x86_64 --target user-sdk64 user-elf64-fixtures check-arch
readelf -h -l build-x86_64/x86_64/user/elf64_hello.elf
```

The build produces `crt0_elf64.o`, `sdk64.o`, `libkos64.a` and both
ELF64 examples in `build-x86_64/x86_64/user/`. The provided linker script
`elf64_user.ld` emits distinct RX and RW PT_LOADs and non-executable
PT_GNU_STACK. A minimal C program can use the SDK and return a status:

```c
#include <kos/user_sdk64.h>
int main(__UINT64_TYPE__ argument) {
    static const char message[] = "Hello from native ELF64\n";
    if (kos64_write(message, sizeof message-1) < 0) return 1;
    return (int)(argument & 255);
}
```

To build a compatible static image, use the same freestanding flags and
linker script as CMake:

```sh
gcc -m64 -O2 -ffreestanding -fno-builtin -nostdlib -fno-pie -fno-pic \
    -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone \
    -mgeneral-regs-only -I kernel/include -c app.c -o app.o
ld -m elf_x86_64 -nostdlib -static --build-id=none -z max-page-size=0x1000 \
    -T kernel/arch/x86_64/user/elf64_user.ld -o app.elf \
    build-x86_64/x86_64/user/crt0_elf64.o app.o build-x86_64/x86_64/user/libkos64.a
```

This produces an image format accepted by the loader, not a way to launch
arbitrary disk files yet.

## Validation

- `elf64_loader_tests` exercises valid headers, explicit ELF32 refusal,
  truncation, range/overflow, page overlap, W^X, entry and stack guard
  checks; unsupported interpreter/dynamic/TLS/executable-stack metadata,
  2000 deterministic mutations, real vm64 private RX/RW-NX mappings,
  zero-fill, allocation/mapping rollback and no leaked frames.
- In QEMU, init launches a real ELF64 program that reads initialized data
  and zeroed BSS (crossing a page), yields, writes a visible SDK marker
  and returns 37. A second ELF64 program executes UD2, is terminated and
  reports vector 6 to its waiting parent. A subsequent copy of the first
  program again observes clean BSS and returns 37. The existing process
  checks continue to verify that all tasks are reaped and frames returned.
- BIOS and OVMF matrices verify 45 init assertions, 12 child faults and
  two successful ELF64 SDK markers. The x64 architecture check now
  covers both real user ELF files as well as the kernel.

Physical hardware, filesystem launches, ELF32 compatibility, interpreter,
dynamic libraries, PIE/ASLR, full POSIX, KCC and general-purpose application
support are not part of this milestone.

## Local acceptance (31 December 2026)

Validated on main dcbcc34c: five ASan/UBSan host suites (ELF64 loader,
process/ABI, interrupts, VM and BootInfo), including 2000 deterministic
mutations and mapping rollback. ELF64 kernel and both ET_EXEC static
fixtures passed the architecture check and have no dynamic section. Full
BIOS and OVMF QEMU matrices passed with 45 checks, 12 child faults and
all frames returned. Normal i386 ISO/FAT32 and ELF32 check passed. The
UEFI test used GRUB EFI modules extracted into a temporary build directory.
