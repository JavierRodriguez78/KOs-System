/* The built-in Ring 3 image (#385), a flat binary built from selftest64.c
 * (see kernel/cmake/x86_64/CMakeLists.txt). Read-only data of the kernel:
 * each process gets private copies of its pages (process64.cpp). */
    .section .rodata
    .balign 4096
    .global kos64_user_image, kos64_user_image_end
kos64_user_image:
    .incbin "selftest64.bin"
kos64_user_image_end:

    // Keep complete ELF64 files, not objcopy-flattened executables.
    .balign 16
    .global kos64_elf_hello, kos64_elf_hello_end
kos64_elf_hello:
    .incbin "elf64_hello.elf"
kos64_elf_hello_end:
    .balign 16
    .global kos64_elf_fault, kos64_elf_fault_end
kos64_elf_fault:
    .incbin "elf64_fault.elf"
kos64_elf_fault_end:

    .section .note.GNU-stack, "", @progbits
