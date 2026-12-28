#include <kos/user_syscall.h>
# Ring 3 migration probe (#324). Each process has its own cookie at the same
# user VA (0x01001000). Every round it loads the general registers and two
# x87 registers with values made from the cookie, spins in user mode long
# enough to be preempted (and moved) with them live, then checks them, its
# own page and its own stack. It writes its tag to its output (a uaccess
# copy on whatever CPU it is on) and sleeps one tick (a switch at a user
# boundary). Exit code: the cookie, or 255 at the first mismatch.
#define DATA    0x01001000
#define ROUNDS  24
#define SPIN    3000000
.section .rodata
.global kos_ring3_migrate_begin, kos_ring3_migrate_end
kos_ring3_migrate_begin:
    mov $DATA, %edi
    pushl (%edi)                    # cookie on its own stack
    movl $ROUNDS, 12(%edi)
round:
    fildl (%edi)                    # st1 = cookie
    fld1                            # st0 = 1
    mov (%edi), %ebx                # ebx = cookie
    lea 0x1111(%ebx), %ecx
    lea 0x2222(%ebx), %edx
    lea 0x3333(%ebx), %esi
    lea 0x4444(%ebx), %ebp
    mov $SPIN, %eax
1:
    dec %eax
    jnz 1b
    mov (%edi), %eax                # its own page still holds its cookie
    cmp %eax, %ebx
    jne fail
    cmp %eax, (%esp)                # and its own stack
    jne fail
    add $0x1111, %eax
    cmp %eax, %ecx
    jne fail
    add $0x1111, %eax
    cmp %eax, %edx
    jne fail
    add $0x1111, %eax
    cmp %eax, %esi
    jne fail
    add $0x1111, %eax
    cmp %eax, %ebp
    jne fail
    fistpl 4(%edi)                  # st0 == 1
    cmpl $1, 4(%edi)
    jne fail
    fistpl 4(%edi)                  # st1 == cookie
    mov (%edi), %eax
    cmp %eax, 4(%edi)
    jne fail
    # uaccess: its own 4-byte tag (page offset 16) to its output
    movl $KOS_SC_ENCODE(1, KOS_SC_CONSOLE_WRITE), %eax
    movl $KOS_SC_STDOUT, %ebx
    lea 16(%edi), %ecx
    movl $4, %edx
    int $KOS_SC_VECTOR
    cmpl $4, %eax
    jne fail
    # one tick asleep: switched out at a user boundary
    movl $KOS_SC_ENCODE(1, KOS_SC_SLEEP_TICKS), %eax
    movl $1, %ebx
    xorl %ecx, %ecx
    xorl %edx, %edx
    int $KOS_SC_VECTOR
    cmpl $KOS_SC_OK, %eax
    je 2f
    cmpl $KOS_SC_E_AGAIN, %eax      # nothing else to run: not slept, fine
    jne fail
2:
    decl 12(%edi)
    jnz round
    movl (%esp), %ebx
    jmp done
fail:
    movl $255, %ebx
done:
    xorl %ecx, %ecx
    xorl %edx, %edx
    movl $KOS_SC_ENCODE(1, KOS_SC_EXIT), %eax
    int $KOS_SC_VECTOR
3:
    jmp 3b
kos_ring3_migrate_end:
.section .note.GNU-stack,"",@progbits
