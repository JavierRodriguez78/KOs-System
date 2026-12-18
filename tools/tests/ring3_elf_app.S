#include <kos/user_syscall.h>
# Freestanding linked ELF32 sample, not a byte array at its final VA.
.section .text
.globl _start
_start:
    testl $15, %esp
    jnz 2f
    cmpl $2, (%esp)
    jne 2f
    movl 4(%esp), %ebx
    cmpl $0x626f7270, (%ebx)        # "prob"
    jne 2f
    cmpw $0x0065, 4(%ebx)          # "e\0"
    jne 2f
    movl 8(%esp), %ecx
    cmpl $0x616c6f68, (%ecx)       # "hola"
    jne 2f
    cmpb $0, 4(%ecx)
    jne 2f
    movl 12(%esp), %eax
    orl 16(%esp), %eax
    orl 20(%esp), %eax
    orl 24(%esp), %eax
    jnz 2f
    movl sample_data, %eax
    cmpl $0xA1B2C3D4, %eax
    jne 2f
    movl sample_bss, %eax
    orl sample_bss+8192, %eax
    jnz 2f
    movl $29, sample_bss+8192
    cmpl $29, sample_bss+8192
    jne 2f
    xor %ebx, %ebx
    xor %ecx, %ecx
    xor %edx, %edx
    movl $KOS_SC_DISCOVER, %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_ABI_VERSION, %eax
    jne 2f
    movl $0x105FA17, %esi
1:
    jmp 1b
2:
    movl $0x105BAD, %esi
3:
    jmp 3b
.section .data
.balign 4
sample_data: .long 0xA1B2C3D4
.section .bss
.balign 4
sample_bss: .space 8196
.section .note.GNU-stack,"",@progbits
