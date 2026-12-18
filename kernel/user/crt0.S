#include <kos/user_syscall.h>
# Initial ELF32 stack layout: argc followed by the argv vector.
.section .text.start,"ax",@progbits
.globl _start
.type _start,@function
_start:
    xorl %ebp, %ebp
    movl (%esp), %ecx
    leal 4(%esp), %edx
    andl $-16, %esp
    subl $8, %esp
    pushl %edx
    pushl %ecx
    call main
    movl %eax, %ebx
    andl $255, %ebx
    movl $KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_EXIT), %eax
    xorl %ecx, %ecx
    xorl %edx, %edx
    int $KOS_SC_VECTOR
    # A valid EXIT never returns. Do not return through an invented address.
1:
    jmp 1b
.size _start, .-_start
.section .note.GNU-stack,"",@progbits
