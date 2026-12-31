/* The built-in Ring 3 programs (#385, #386): static ELF64 executables
 * (kos/user_image64.h, KOS64_ELF_*) and one ELF32 the kernel must refuse,
 * built by kernel/cmake/x86_64/CMakeLists.txt. Read-only data of the
 * kernel: the loader (process64.cpp) checks a file every time it makes a
 * process from it, and each process gets private copies of its pages. */
    .section .rodata
    .global kos64_elf_selftest, kos64_elf_selftest_end, kos64_elf_hello, kos64_elf_hello_end
    .global kos64_elf_crash, kos64_elf_crash_end, kos64_elf_i386, kos64_elf_i386_end
    .balign 8
kos64_elf_selftest:
    .incbin "selftest64.elf"
kos64_elf_selftest_end:
    .balign 8
kos64_elf_hello:
    .incbin "hello64.elf"
kos64_elf_hello_end:
    .balign 8
kos64_elf_crash:
    .incbin "crash64.elf"
kos64_elf_crash_end:
    .balign 8
kos64_elf_i386:
    .incbin "i386_fixture.elf"
kos64_elf_i386_end:

    .global kos64_elf_legacy_hello, kos64_elf_legacy_hello_end
    .global kos64_elf_legacy_fault, kos64_elf_legacy_fault_end
    .balign 8
kos64_elf_legacy_hello:
    .incbin "elf64_hello.elf"
kos64_elf_legacy_hello_end:
    .balign 8
kos64_elf_legacy_fault:
    .incbin "elf64_fault.elf"
kos64_elf_legacy_fault_end:
    .section .note.GNU-stack, "", @progbits
