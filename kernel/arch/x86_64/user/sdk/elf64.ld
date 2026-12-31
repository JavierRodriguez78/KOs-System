/* Link script of the x86-64 Ring 3 SDK (#386): a static ELF64 executable at
 * KOS64_IMAGE_BASE (0x400000), one segment per permission, each starting on
 * a page of its own, as kernel/include/process/elf64.hpp requires:
 *   text    R X  the headers, crt0 and code
 *   rodata  R
 *   data    RW   data and bss (bss: memory past the file bytes)
 * and PT_GNU_STACK RW: the stack is never executable. */
OUTPUT_FORMAT("elf64-x86-64")
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

PHDRS
{
    text PT_LOAD FILEHDR PHDRS FLAGS(5);
    rodata PT_LOAD FLAGS(4);
    data PT_LOAD FLAGS(6);
    stack PT_GNU_STACK FLAGS(6);
}

SECTIONS
{
    . = 0x400000 + SIZEOF_HEADERS;
    .text : { KEEP(*(.text.start)) *(.text .text.*) } :text
    . = ALIGN(4096);
    .rodata : { *(.rodata .rodata.*) } :rodata
    . = ALIGN(4096);
    .data : { *(.data .data.*) } :data
    .bss : { *(.bss .bss.*) *(COMMON) } :data
    /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) *(.got*) *(.plt*) *(.interp) *(.dynamic) }
}
