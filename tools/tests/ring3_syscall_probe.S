#include <kos/user_syscall.h>
# Real v1 syscall gate, no test-only call mechanism.
.section .rodata
.global kos_ring3_syscall_begin, kos_ring3_syscall_end
kos_ring3_syscall_begin:
    movl $0x31415926, %edi
    xorl %ebx, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx

    movl $KOS_SC_DISCOVER, %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_ABI_VERSION, %eax
    jne 2f
    movl $KOS_SC_ENCODE(2, KOS_SC_GET_ABI_INFO), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_VERSION, %eax
    jne 2f
    movl $KOS_SC_ENCODE(1, 0x7FFF), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_OPERATION, %eax
    jne 2f

    subl $KOS_SC_ABI_INFO_SIZE, %esp
    movl $0x12344321, (%esp)
    movl %esp, %ebx
    movl $(KOS_SC_ABI_INFO_SIZE - 1), %ecx
    movl $KOS_SC_ENCODE(1, KOS_SC_GET_ABI_INFO), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_ARGUMENT, %eax
    jne 2f
    cmpl $0x12344321, (%esp)
    jne 2f
    movl $KOS_SC_ABI_INFO_SIZE, %ecx
    xorl %ebx, %ebx                # a synthetic invalid buffer address
    movl $KOS_SC_ENCODE(1, KOS_SC_GET_ABI_INFO), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_ADDRESS, %eax
    jne 2f
    movl %esp, %ebx
    movl $KOS_SC_ENCODE(1, KOS_SC_GET_ABI_INFO), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_OK, %eax
    jne 2f
    cmpl %esp, %ebx
    jne 2f
    cmpl $KOS_SC_ABI_INFO_SIZE, %ecx
    jne 2f
    testl %edx, %edx
    jnz 2f
    cmpl $KOS_SC_ABI_INFO_SIZE, (%esp)
    jne 2f
    cmpl $KOS_SC_ABI_VERSION, 4(%esp)
    jne 2f
    cmpl $4096, 8(%esp)
    jne 2f
    cmpl $0, 12(%esp)
    jne 2f

    # Valid writable buffer, but this ordinary probe has no MAC status grant.
    movl $0x12344321, (%esp)
    movl $KOS_SC_ENCODE(1, KOS_SC_MAC_STATUS), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_ACCESS, %eax
    jne 2f
    cmpl $0x12344321, (%esp)
    jne 2f

    movl $KOS_SC_ENCODE(1, KOS_SC_YIELD), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_ARGUMENT, %eax  # still carrying the description arguments
    jne 2f
    xorl %ebx, %ebx
    xorl %ecx, %ecx
    movl $KOS_SC_ENCODE(1, KOS_SC_YIELD), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_OK, %eax
    jne 2f
    cmpl $0x31415926, %edi
    jne 2f
    movl $KOS_SC_STDOUT, %ebx
    movl %esp, %ecx
    movl $1, %edx
    movl $KOS_SC_ENCODE(1, KOS_SC_CONSOLE_WRITE), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_HANDLE, %eax    # this test is started without a console grant
    jne 2f
    movl $256, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    movl $KOS_SC_ENCODE(1, KOS_SC_EXIT), %eax
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_E_ARGUMENT, %eax
    jne 2f
    movl $0x104FA17, %esi
1:
    jmp 1b
2:
    movl $0x104BAD, %esi
3:
    jmp 3b
kos_ring3_syscall_end:
.section .note.GNU-stack,"",@progbits
