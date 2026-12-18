# Position-independent code copied into a single read-only user page.
.section .rodata
.global kos_ring3_context_begin, kos_ring3_context_end
kos_ring3_context_begin:
    movw %cs, %ax
    cmpw $0x23, %ax
    jne 2f
    movw %ss, %ax
    cmpw $0x2b, %ax
    jne 2f
    pushfl
    popl %eax
    andl $0x7300, %eax          # only IF is allowed in this subset
    cmpl $0x0200, %eax
    jne 2f
    xorl %eax, %eax
    movw %ax, %fs
    movw %ax, %gs
    subl $16, %esp
    movl $0x13572468, 4(%esp)
    movl $0x24681357, %edi
    fld1                       # this value must survive scheduling
    std                        # the kernel must clear DF while it runs
1:
    pushfl
    popl %eax
    testl $0x400, %eax
    jz 2f
    movw %fs, %ax
    testw %ax, %ax
    jnz 2f
    movw %gs, %ax
    testw %ax, %ax
    jnz 2f
    cmpl $0x24681357, %edi
    jne 2f
    cmpl $0x13572468, 4(%esp)
    jne 2f
    fistl (%esp)
    cmpl $1, (%esp)
    jne 2f
    incl %ebx
    jmp 1b
2:
    movl $0xBAD0101, %ebx
3:
    jmp 3b
kos_ring3_context_end:
.section .note.GNU-stack,"",@progbits
