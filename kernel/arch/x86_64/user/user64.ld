/* A built-in x86-64 Ring 3 program image (#385): flat, loaded at 0x400000.
 * Text and read-only data first (mapped RX), then data and bss from the next
 * page (mapped RW, NX). The header at the start tells the kernel where each
 * part ends; objcopy -O binary keeps everything up to the end of .data. */
OUTPUT_FORMAT("elf64-x86-64")
ENTRY(kos64_user_start)

SECTIONS
{
    . = 0x400000;
    .text : {
        KEEP(*(.text.header))
        *(.text .text.*)
        *(.rodata .rodata.*)
    }
    . = ALIGN(4096);
    kos64_text_end = .;
    .data : { *(.data .data.*) }
    kos64_data_end = .;
    .bss : { *(.bss .bss.*) *(COMMON) }
    kos64_bss_end = .;
    /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) *(.got*) *(.plt*) }
}
