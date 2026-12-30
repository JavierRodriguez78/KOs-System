/* x86-64 kernel entry (#379): the build profile's skeleton.
 *
 * This only proves that the x86_64 profile assembles, compiles and links an
 * ELF64 kernel with common code. It is not bootable yet: a loader enters in
 * 32-bit protected mode, and the switch to long mode, the Multiboot2 header
 * and the serial console come with #380.
 */
    .section .text
    .code64
    .global _start
    .extern kos_x86_64_main
_start:
    cli
    lea     kos_boot_stack_top(%rip), %rsp
    call    kos_x86_64_main
1:  hlt
    jmp     1b

    .section .bss
    .balign 16
kos_boot_stack:
    .skip   16384
kos_boot_stack_top:

    .section .note.GNU-stack,"",@progbits
