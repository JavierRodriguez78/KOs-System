/* crt0 of the x86-64 Ring 3 SDK (#386): the entry point of every program
 * built with it. The kernel starts a process with RSP at the top of its
 * stack, RDI = 0 and RSI = SPAWN's argument (kos/user_image64.h).
 * main(arg); its return value is the exit code. */
    .section .text.start, "ax"
    .global _start
    .type _start, @function
_start:
    xorl %ebp, %ebp
    andq $-16, %rsp
    movq %rsi, %rdi
    call main
    movzbl %al, %edi
    call kos_exit
    ud2
    .size _start, . - _start

    .section .note.GNU-stack, "", @progbits
