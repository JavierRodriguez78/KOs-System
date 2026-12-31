/* Minimal SysV ELF64 entry. RDI = registered program id, RSI = argument.
 * main(uint64_t argument) returns an 8-bit process exit status. */
    .section .text.start,"ax",@progbits
    .global _start
    .type _start,@function
_start:
    xorl %ebp,%ebp
    andq $-16,%rsp
    movq %rsi,%rdi
    call main
    movzbl %al,%edi
    movl $0x10004,%eax              /* KOS64 ABI v1, EXIT */
    xorl %esi,%esi
    xorl %edx,%edx
    int $0x83
    ud2
    .size _start,.-_start
    .section .note.GNU-stack,"",@progbits
