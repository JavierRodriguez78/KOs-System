/* Boot diagnostic traps for the x86-64 kernel (#380): the 32 CPU exception
 * vectors print what happened on the serial console and halt, instead of a
 * silent triple fault. The full interrupt port is #384.
 *
 * Every stub leaves the same frame: vector, error code (0 when the CPU pushes
 * none), then the CPU's RIP, CS, RFLAGS, RSP, SS.
 */
    .section .text
    .code64

.macro TRAP_NOERR n
    .balign 16
kos64_trap_\n:
    pushq $0
    pushq $\n
    jmp kos64_trap_common
.endm
.macro TRAP_ERR n
    .balign 16
kos64_trap_\n:
    pushq $\n
    jmp kos64_trap_common
.endm

TRAP_NOERR 0
TRAP_NOERR 1
TRAP_NOERR 2
TRAP_NOERR 3
TRAP_NOERR 4
TRAP_NOERR 5
TRAP_NOERR 6
TRAP_NOERR 7
TRAP_ERR   8
TRAP_NOERR 9
TRAP_ERR   10
TRAP_ERR   11
TRAP_ERR   12
TRAP_ERR   13
TRAP_ERR   14
TRAP_NOERR 15
TRAP_NOERR 16
TRAP_ERR   17
TRAP_NOERR 18
TRAP_NOERR 19
TRAP_NOERR 20
TRAP_ERR   21
TRAP_NOERR 22
TRAP_NOERR 23
TRAP_NOERR 24
TRAP_NOERR 25
TRAP_NOERR 26
TRAP_NOERR 27
TRAP_NOERR 28
TRAP_ERR   29
TRAP_ERR   30
TRAP_NOERR 31

kos64_trap_common:
    cli
    movq %rsp, %rdi                 /* struct kos64_trap_frame * */
    andq $-16, %rsp                 /* the C handler expects an aligned stack */
    call kos64_trap
1:  cli
    hlt
    jmp 1b

    .section .rodata
    .balign 8
    .global kos64_trap_stubs
kos64_trap_stubs:
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    .quad kos64_trap_\n
    .endr

    .section .note.GNU-stack, "", @progbits
