# ap_trampoline.s - start-up code for application processors.
#
# The BSP copies the bytes between ap_trampoline_start and ap_trampoline_end
# to physical 0x8000 and sends INIT + STARTUP IPIs with vector 0x08. Each AP
# starts here in real mode (CS:IP = 0800:0000), switches to protected mode with
# a temporary flat GDT, turns on the kernel's paging (CR3/CR0/CR4 copied from
# the BSP), loads the kernel GDT/IDT and far-jumps to ap_main(cpu) on the stack
# the BSP prepared ([return address][cpu index]).
#
# The parameter block (ap_tr_data) is filled by the BSP before each start; its
# layout must match struct TrampolineData in smp.cpp.

.set TRAMP, 0x8000

.section .data
.global ap_trampoline_start
.global ap_trampoline_end
.global ap_tr_data

.code16
ap_trampoline_start:
    cli
    cld
    xorw %ax, %ax
    movw %ax, %ds
    lgdtl (tr_gdtr - ap_trampoline_start + TRAMP)
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    ljmpl $0x08, $((tr_pm32 - ap_trampoline_start + TRAMP))

.code32
tr_pm32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs
    movl (tr_cr4 - ap_trampoline_start + TRAMP), %eax
    movl %eax, %cr4
    movl (tr_cr3 - ap_trampoline_start + TRAMP), %eax
    movl %eax, %cr3
    movl (tr_cr0 - ap_trampoline_start + TRAMP), %eax          # PE | PG and the BSP's other CR0 bits
    movl %eax, %cr0
    lgdt (tr_kgdtr - ap_trampoline_start + TRAMP)
    lidt (tr_kidtr - ap_trampoline_start + TRAMP)
    movl (tr_kds - ap_trampoline_start + TRAMP), %eax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw %ax, %fs
    movw %ax, %gs
    movl (tr_stack - ap_trampoline_start + TRAMP), %esp
    ljmp *((tr_kjump - ap_trampoline_start + TRAMP))           # kernel CS : ap_main

.balign 8
tr_gdt:
    .quad 0
    .quad 0x00CF9A000000FFFF         # 0x08: flat 32-bit code
    .quad 0x00CF92000000FFFF         # 0x10: flat 32-bit data
tr_gdtr:
    .word 23
    .long (tr_gdt - ap_trampoline_start + TRAMP)

.balign 4
ap_tr_data:
tr_cr0:     .long 0                  # +0
tr_cr3:     .long 0                  # +4
tr_cr4:     .long 0                  # +8
tr_stack:   .long 0                  # +12
tr_kjump:   .long 0                  # +16 offset
            .word 0                  # +20 selector
            .word 0
tr_kds:     .long 0                  # +24
tr_kgdtr:   .word 0                  # +28 limit
            .long 0                  # +30 base
            .word 0
tr_kidtr:   .word 0                  # +36 limit
            .long 0                  # +38 base
            .word 0
ap_trampoline_end:

    .section .note.GNU-stack,"",@progbits
