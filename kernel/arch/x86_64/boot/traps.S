/* x86-64 interrupt entry (#380, #383, #384): one stub per vector, 0-255.
 *
 * Every stub leaves the same frame (kos::x64irq::Frame): the 15 general
 * registers, vector, error code (0 when the CPU pushes none), then the CPU's
 * RIP, CS, RFLAGS, RSP, SS. kos64_interrupt (interrupts64.cpp) routes it:
 * IRQ, timer, a system call, a Ring 3 fault (ends the program) or a kernel
 * fault (panic, never returns). It may rewrite the CPU part of the frame (a
 * probe or a user program ending resumes in the kernel) and it returns the
 * frame to resume, another process's after a switch (#385), so the return
 * is always through a frame: registers back, iretq.
 */
    .section .text
    .code64

.macro STUB n
    .balign 16
kos64_isr_\n:
    .if (\n == 8) || ((\n >= 10) && (\n <= 14)) || (\n == 17) || (\n == 21) || (\n == 29) || (\n == 30)
    .else
    pushq $0
    .endif
    pushq $\n
    jmp kos64_isr_common
.endm

    .altmacro
.macro STUBS from, to
    STUB %from
    .if \to-\from
    STUBS %(from+1), \to
    .endif
.endm
    STUBS 0, 63
    STUBS 64, 127
    STUBS 128, 191
    STUBS 192, 255
    .noaltmacro

kos64_isr_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rsi
    pushq %rdi
    pushq %rbp
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    pushq $0x2                      /* RFLAGS = 2: DF off, and AC off: Ring 3 may */
    popfq                           /* set AC, which would turn SMAP off in here */
    movq %rsp, %rdi                 /* Frame* */
    andq $-16, %rsp                 /* the C handler expects an aligned stack */
    call kos64_interrupt
    movq %rax, %rsp                 /* the frame to resume: this one or another (#385) */
    movq %rsp, %rbx                 /* (every register comes back from the frame below) */
    andq $-16, %rsp
    call kos64_kernel_leave         /* #387: the lock goes only once off the stack it was taken */
    movq %rbx, %rsp                 /* on: another CPU may resume that context now */
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rbp
    popq %rdi
    popq %rsi
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    addq $16, %rsp                  /* vector, error code */
    iretq

    .section .rodata
    .balign 8
    .global kos64_isr_table
    .altmacro
.macro ENTRY n
    .quad kos64_isr_\n
.endm
.macro ENTRIES from, to
    ENTRY %from
    .if \to-\from
    ENTRIES %(from+1), \to
    .endif
.endm
kos64_isr_table:
    ENTRIES 0, 63
    ENTRIES 64, 127
    ENTRIES 128, 191
    ENTRIES 192, 255
    .noaltmacro

    .section .text

/* int kos64_probe(void (*fn)(void*), void* arg) (#383)
 * Calls fn(arg) with a fault armed: returns 0 when fn returns, 1 when a CPU
 * exception stopped it (kos64_interrupt recorded it and resumed here). The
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
    subq $8, %rsp                   /* SysV: align before calling fn */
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
2:  addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret

/* void kos64_enter_user(rip, rsp, rdi_value, rsi_value, rflags): iretq to
 * Ring 3 (user code 0x23, user data 0x1b). Never returns: the program ends
 * in a fault, caught by kos64_probe. */
    .global kos64_enter_user
kos64_enter_user:
    movq %rdi, %rax
    movq %rdx, %rdi
    pushq $0x1b                     /* SS */
    pushq %rsi                      /* RSP */
    pushq %r8                       /* RFLAGS (0x2: IF off, 0x202: on) */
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
    .global kos64_user_read, kos64_user_write, kos64_user_jump, kos64_user_spin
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
/* #384: wait, interrupts on, until the kernel's timer has counted 10 ticks
 * taken in Ring 3 into the data page, then fault (RDI = 0): the user-fault
 * route must end this program and the kernel go on. */
kos64_user_spin:
    pause
    cmpq $10, (%rsi)
    jb kos64_user_spin
    movq (%rdi), %rax
    ud2
kos64_user_blob_end:

    .section .data
    .balign 8
    .global kos64_probe_rsp, kos64_probe_armed
kos64_probe_rsp:   .quad 0
kos64_probe_armed: .long 0

    .section .note.GNU-stack, "", @progbits
