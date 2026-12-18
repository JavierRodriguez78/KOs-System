#include <kos/user_syscall.h>
# Each task has different data in its own directory at the same user VA.
.section .rodata
.global kos_ring3_smp_begin, kos_ring3_smp_end
kos_ring3_smp_begin:
    mov $0x01001000, %edi
    mov (%edi), %eax
    push %eax
    xorl %eax, %eax
    movw %ax, %gs
    fildl (%edi)
    movl $12, %esi
1:
    movl $1300000, %ecx
2:
    decl %ecx
    jnz 2b
    xorl %ebx, %ebx
    xorl %edx, %edx
    movl $KOS_SC_ENCODE(1, KOS_SC_YIELD), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_OK, %eax
    jne 3f
    movw %gs, %ax
    testw %ax, %ax
    jnz 3f
    movl (%esp), %eax
    cmpl %eax, (%edi)
    jne 3f
    fistl 4(%edi)
    cmpl %eax, 4(%edi)
    jne 3f
    decl %esi
    jnz 1b
    movl (%esp), %ebx
    jmp 4f
3:
    movl $255, %ebx
4:
    xorl %ecx, %ecx
    xorl %edx, %edx
    movl $KOS_SC_ENCODE(1, KOS_SC_EXIT), %eax
    int $KOS_SC_VECTOR
5:
    jmp 5b
kos_ring3_smp_end:
.section .note.GNU-stack,"",@progbits
