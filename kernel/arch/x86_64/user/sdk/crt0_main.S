/* crt0 of the x86-64 session's programs (#389): what EXEC starts.
 * The kernel enters with RDI = argc, RSI = argv (the strings and the
 * pointer array at the top of the stack, kos64_proc_exec), RSP below them.
 * main(argc, argv); its return value is the exit code (the low byte).
 * Freestanding: no libkos64 needed, the exit is the syscall itself. */
    .section .text.start, "ax"
    .global _start
    .type _start, @function
_start:
    xorl %ebp, %ebp
    andq $-16, %rsp
    call main
    movzbl %al, %edi
    xorl %esi, %esi
    xorl %edx, %edx
    movl $((1 << 16) | 4), %eax       /* KOS64_SC_ENCODE(1, KOS64_SC_EXIT) */
    int $0x83
    ud2
    .size _start, . - _start
    .section .note.GNU-stack, "", @progbits
