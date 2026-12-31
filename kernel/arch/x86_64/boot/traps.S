/* Boot diagnostic traps for the x86-64 kernel (#380): the 32 CPU exception
 * vectors print what happened on the serial console and halt, instead of a
 * silent triple fault. The full interrupt port is #384.
 *
 * Every stub leaves the same frame: vector, error code (0 when the CPU pushes
 * none), then the CPU's RIP, CS, RFLAGS, RSP, SS.
 *
 * With a probe armed (#383) a fault is recorded and the probe resumes
 * instead: that is how the boot checks its page protections.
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
    movq %rsp, %rbx                 /* the interrupted code never sees rbx again */
    andq $-16, %rsp                 /* the C handler expects an aligned stack */
    call kos64_trap
    testl %eax, %eax
    jz 1f
    /* An armed probe (#383): kos64_trap rewrote RIP/CS/RFLAGS/RSP/SS to
     * kos64_probe_resume in Ring 0; drop vector and error code and go there. */
    movq %rbx, %rsp
    addq $16, %rsp
    iretq
1:  cli
    hlt
    jmp 1b

/* int kos64_probe(void (*fn)(void*), void* arg) (#383)
 * Calls fn(arg) with a fault armed: returns 0 when fn returns, 1 when a CPU
 * exception stopped it (kos64_trap recorded it and resumed here). The
 * callee-saved registers are restored either way, so it works from Ring 0
 * code, from Ring 3 (kos64_enter_user) and past a stack guard. */
    .global kos64_probe, kos64_probe_resume
kos64_probe:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    movq %rsp, kos64_probe_rsp(%rip)
    movl $1, kos64_probe_armed(%rip)
    movq %rdi, %rax
    movq %rsi, %rdi
    call *%rax
    movl $0, kos64_probe_armed(%rip)
    xorl %eax, %eax
    jmp 2f
kos64_probe_resume:
    movl $1, %eax
2:  popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret

/* void kos64_enter_user(rip, rsp, rdi_value, rsi_value): iretq to Ring 3
 * (user code 0x23, user data 0x1b), interrupts off. Never returns: the
 * program ends in a fault caught by kos64_probe. */
    .global kos64_enter_user
kos64_enter_user:
    movq %rdi, %rax
    movq %rdx, %rdi
    pushq $0x1b                     /* SS */
    pushq %rsi                      /* RSP */
    pushq $0x2                      /* RFLAGS: IF off */
    pushq $0x23                     /* CS */
    pushq %rax                      /* RIP */
    movq %rcx, %rsi
    iretq

/* void kos64_call_on_stack(top, fn, arg): fn(arg) on another stack */
    .global kos64_call_on_stack
kos64_call_on_stack:
    pushq %rbp
    movq %rsp, %rbp
    movq %rdi, %rsp
    movq %rdx, %rdi
    call *%rsi
    movq %rbp, %rsp
    popq %rbp
    ret

/* Ring 3 probe code (#383), copied to a program page. RDI = the address to
 * try, RSI = the program's own data page (a counter it increments first, so
 * the kernel sees what it could do before the fault). Offsets from
 * kos64_user_blob: */
    .global kos64_user_blob, kos64_user_blob_end
    .global kos64_user_read, kos64_user_write, kos64_user_jump
    .balign 16
kos64_user_blob:
    ret                             /* offset 0: what a Ring 0 call (SMEP probe) finds */
kos64_user_read:
    incq (%rsi)
    movq (%rdi), %rax
    ud2
kos64_user_write:
    incq (%rsi)
    movq %rax, (%rdi)
    ud2
kos64_user_jump:
    incq (%rsi)
    jmp *%rdi
kos64_user_blob_end:

    .section .data
    .balign 8
    .global kos64_probe_rsp, kos64_probe_armed
kos64_probe_rsp:   .quad 0
kos64_probe_armed: .long 0

    .section .rodata
    .balign 8
    .global kos64_trap_stubs
kos64_trap_stubs:
    .irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31
    .quad kos64_trap_\n
    .endr

    .section .note.GNU-stack, "", @progbits
