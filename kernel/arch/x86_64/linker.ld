/* x86-64 kernel layout (#379). Linked at 1 MiB, identity mapped, until the
 * boot path (#380) and the higher-half layout (#383) exist. */
ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

PHDRS
{
    text   PT_LOAD FLAGS(4 | 1);  /* R X */
    rodata PT_LOAD FLAGS(4);      /* R   */
    data   PT_LOAD FLAGS(4 | 2);  /* R W */
}

SECTIONS
{
    . = 0x100000;
    kernel_start = .;

    .text ALIGN(4K) : { *(.multiboot) *(.text*) } :text
    .rodata ALIGN(4K) : { *(.rodata*) } :rodata
    .data ALIGN(4K) : { *(.data*) } :data
    .bss ALIGN(4K) (NOLOAD) : { *(.bss*) *(COMMON) } :data

    kernel_end = .;

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
