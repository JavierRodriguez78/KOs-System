/* x86-64 application processor start (#387).
 *
 * kos64_ap_tramp..kos64_ap_tramp_end is copied by smp64.cpp to a page below
 * 1 MiB (picked from the firmware's map, kernel/include/smp/x64_smp.hpp);
 * the STARTUP IPI's vector is that page's number, so the AP begins here in
 * real mode with CS = page >> 4, IP = 0. It needs no stack until long mode
 * and reaches everything through EBX = the page's physical address:
 *
 *   real mode   says "reached" (T_ALIVE), loads the trampoline's GDT, PE on;
 *   32-bit      PAE, CR3 = the trampoline's tables (the kernel half of the
 *               kernel's space and this one page, identity, read + execute),
 *               EFER.LME (+ NXE when the BSP uses NX: the kernel's tables
 *               carry NX bits), paging on;
 *   64-bit      RSP = the AP's own stack (above a guard page), RDI = its
 *               record, then kos64_ap_long in the kernel's text.
 *
 * The BSP fills the data fields (T_*) before each STARTUP: the GDT base and
 * the far pointers depend on the page, the stack and record on the CPU.
 * kos64_ap_main (smp64.cpp) then leaves these tables for the kernel's own
 * space, so the identity page is never seen by anything else.
 */
    .set EFER, 0xC0000080

    .section .rodata
    .balign 16
    .global kos64_ap_tramp, kos64_ap_tramp_end
    .global kos64_ap_tramp_gdtr, kos64_ap_tramp_far32, kos64_ap_tramp_far64
    .global kos64_ap_tramp_cr3, kos64_ap_tramp_efer, kos64_ap_tramp_stack, kos64_ap_tramp_arg, kos64_ap_tramp_alive
    .global kos64_ap_tramp_gdt, kos64_ap_tramp_pm32, kos64_ap_tramp_lm64

#define T(label) label - kos64_ap_tramp

    .code16
kos64_ap_tramp:
    cli
    cld
    movw %cs, %ax
    movw %ax, %ds
    xorl %ebx, %ebx
    movw %ax, %bx
    shll $4, %ebx                       /* EBX = this page, physical */
    movl $1, T(kos64_ap_tramp_alive)    /* the BSP sees the AP reached real mode */
    lgdtl T(kos64_ap_tramp_gdtr)
    movl %cr0, %eax
    orl $1, %eax                        /* PE */
    movl %eax, %cr0
    ljmpl *T(kos64_ap_tramp_far32)

    .code32
kos64_ap_tramp_pm32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movl %cr4, %eax
    orl $(1 << 5), %eax                 /* PAE */
    movl %eax, %cr4
    movl T(kos64_ap_tramp_cr3)(%ebx), %eax
    movl %eax, %cr3
    movl $EFER, %ecx
    rdmsr
    orl T(kos64_ap_tramp_efer)(%ebx), %eax
    wrmsr
    movl %cr0, %eax
    orl $0x80000001, %eax               /* PG | PE */
    movl %eax, %cr0
    ljmpl *T(kos64_ap_tramp_far64)(%ebx)

    .code64
kos64_ap_tramp_lm64:
    movl %ebx, %ebx                     /* the upper half is undefined after the switch */
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorw %ax, %ax
    movw %ax, %fs
    movw %ax, %gs
    movq T(kos64_ap_tramp_stack)(%rbx), %rsp
    movq T(kos64_ap_tramp_arg)(%rbx), %rdi
    xorl %ebp, %ebp
    movabsq $kos64_ap_long, %rax
    jmp *%rax

    .balign 8
kos64_ap_tramp_gdt:
    .quad 0
    .quad 0x00AF9A000000FFFF            /* 0x08: 64-bit code, as the kernel's */
    .quad 0x00CF92000000FFFF            /* 0x10: data */
    .quad 0x00CF9A000000FFFF            /* 0x18: 32-bit code, for the stage between */
kos64_ap_tramp_gdtr:
    .short 4 * 8 - 1
    .long 0                             /* page + T(kos64_ap_tramp_gdt) */
    .balign 8
kos64_ap_tramp_far32:
    .long 0                             /* page + T(kos64_ap_tramp_pm32) */
    .short 0x18
    .balign 8
kos64_ap_tramp_far64:
    .long 0                             /* page + T(kos64_ap_tramp_lm64) */
    .short 0x08
    .balign 8
kos64_ap_tramp_cr3:   .long 0           /* below 4 GiB: a 32-bit move */
kos64_ap_tramp_efer:  .long 0           /* bits to set: LME, NXE */
kos64_ap_tramp_stack: .quad 0
kos64_ap_tramp_arg:   .quad 0
kos64_ap_tramp_alive: .long 0
    .balign 8
kos64_ap_tramp_end:

/* In the kernel's text: on the AP's own stack (16-byte aligned), with RDI =
 * its record. kos64_ap_main never returns; if it did, the AP stops here. */
    .section .text
    .global kos64_ap_long
kos64_ap_long:
    call kos64_ap_main
1:  cli
    hlt
    jmp 1b

    .section .note.GNU-stack, "", @progbits
