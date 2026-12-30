/* x86-64 kernel layout (#383): loaded at 1 MiB, run in the top 2 GiB.
 *
 * .boot (low, VMA = LMA): the Multiboot2 header, the 32-bit stage and its
 * page tables; it runs before paging and is not mapped once the kernel's own
 * address space is loaded. Everything else is linked at KERNEL_VMA + its
 * physical address (-mcmodel=kernel) and mapped page by page with its own
 * permissions: text RX, rodata R, data and bss RW + NX. */
ENTRY(_start)
OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)

KERNEL_VMA = 0xFFFFFFFF80000000;

PHDRS
{
    boot   PT_LOAD FLAGS(4 | 2 | 1);  /* R W X: before paging only */
    text   PT_LOAD FLAGS(4 | 1);      /* R X */
    rodata PT_LOAD FLAGS(4);          /* R   */
    data   PT_LOAD FLAGS(4 | 2);      /* R W */
}

SECTIONS
{
    . = 0x100000;
    kos_image_phys_start = .;

    .boot : { *(.multiboot) *(.text.boot32) *(.rodata.boot32) *(.data.boot32) } :boot
    .boot.bss ALIGN(4K) (NOLOAD) : { *(.bss.boot32) } :boot

    . = ALIGN(4K) + KERNEL_VMA;

    .text ALIGN(4K) : AT(ADDR(.text) - KERNEL_VMA) { kos_text_start = .; *(.text*) kos_text_end = .; } :text
    .rodata ALIGN(4K) : AT(ADDR(.rodata) - KERNEL_VMA) { kos_rodata_start = .; *(.rodata*) kos_rodata_end = .; } :rodata
    .data ALIGN(4K) : AT(ADDR(.data) - KERNEL_VMA) { kos_data_start = .; *(.data*) } :data
    .bss ALIGN(4K) (NOLOAD) : AT(ADDR(.bss) - KERNEL_VMA) { kos_bss_start = .; *(.bss*) *(COMMON) . = ALIGN(16); kos_bss_end = .; } :data

    . = ALIGN(4K);
    kernel_end = .;
    kos_image_phys_end = kernel_end - KERNEL_VMA;

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
