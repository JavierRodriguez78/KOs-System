/* x86-64 kernel layout (#379, #380). Linked and loaded at 1 MiB; the boot
 * code identity maps the first 1 GiB. The higher half comes with #383. */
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
    .bss ALIGN(4K) (NOLOAD) : { kos_bss_start = .; *(.bss*) *(COMMON) . = ALIGN(16); kos_bss_end = .; } :data

    kernel_end = .;

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
