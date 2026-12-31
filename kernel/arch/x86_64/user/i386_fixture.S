/* An ELF32 i386 program (#386): x86-64 must refuse it by name (E_FORMAT,
 * "an ELF32 (i386) program"), never try to run it. Built with --32. */
    .text
    .global _start
_start:
    movl $1, %eax
    int $0x80
    hlt
