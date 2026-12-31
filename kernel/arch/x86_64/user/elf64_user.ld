/* Native static ELF64, no interpreter or dynamic relocations. The program
 * headers are the only load authority, and never overlap at page level. */
OUTPUT_FORMAT("elf64-x86-64")
ENTRY(_start)
PHDRS {
    text PT_LOAD FLAGS(5);           /* RX */
    data PT_LOAD FLAGS(6);           /* RW (NX on capable CPUs) */
    stack PT_GNU_STACK FLAGS(6);
}
SECTIONS {
    . = 0x400000;
    .text : { KEEP(*(.text.start)) *(.text .text.*) *(.rodata .rodata.*) } :text
    . = ALIGN(4096);
    .data : { *(.data .data.*) } :data
    .bss (NOLOAD) : { *(.bss .bss.*) *(COMMON) } :data
    /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) *(.got*) *(.plt*) }
}
