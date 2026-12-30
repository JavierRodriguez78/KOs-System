/* x86-64 kernel entry (#380): Multiboot2 from a BIOS loader to long mode.
 *
 * GRUB's multiboot2 enters in 32-bit protected mode, paging off, with
 * EAX = 0x36d76289 and EBX = the boot information (physical, below 4 GiB).
 * This file:
 *   1. (32-bit) opens COM1 for diagnostics and says it is running;
 *   2. checks the magic, CPUID, long mode and PAE; on a failure prints why
 *      (serial and VGA text) and halts, so no failure is silent;
 *   3. clears .bss, maps the first 1 GiB twice with 2 MiB pages (identity,
 *      and at KERNEL_VMA where the kernel is linked, #383), enables PAE,
 *      EFER.LME and paging, loads a 64-bit GDT and far jumps;
 *   4. (64-bit, still low) jumps to the kernel's high address;
 *   5. reloads the data segments, sets a 16-byte aligned stack and calls
 *      kos_x86_64_main(magic, info). The kernel then builds its own address
 *      space (vm64.cpp) and drops these boot tables, the identity map with
 *      them.
 * This file's 32-bit code, data and page tables are in the low .boot
 * sections (VMA = LMA); a high symbol is reached through its physical
 * address, symbol - KERNEL_VMA.
 * The memory map, modules and framebuffer are read later (#381).
 *
 * The same entry serves BIOS and UEFI (#382): GRUB x86_64-efi ends Boot
 * Services and enters here in the same 32-bit state as the BIOS GRUB.
 */
    .set MB2_MAGIC,        0xE85250D6
    .set MB2_ARCH_I386,    0
    .set MB2_BOOT_MAGIC,   0x36d76289
    .set COM1,             0x3F8
    .set EFER,             0xC0000080
    .set KERNEL_VMA,       0xFFFFFFFF80000000

/* ---- Multiboot2 header: within the first 32 KiB, 8-byte aligned */
    .section .multiboot, "a"
    .balign 8
mb2_header:
    .long MB2_MAGIC
    .long MB2_ARCH_I386
    .long mb2_header_end - mb2_header
    .long -(MB2_MAGIC + MB2_ARCH_I386 + (mb2_header_end - mb2_header))
    /* Framebuffer request (#382), optional, no preferred mode: under UEFI
     * GRUB keeps the GOP mode (gfxpayload=keep) and passes it as tag 8, so
     * the kernel has a screen without the classic BIOS. The BIOS config sets
     * gfxpayload=text: VGA text stays, for the 32-bit stage's error line. */
    .balign 8
    .short 5, 1                     /* type 5, flags: optional */
    .long 20
    .long 0, 0, 0                   /* width, height, depth: any */
    .balign 8
    .short 0, 0                     /* end tag */
    .long 8
mb2_header_end:

/* ---- 32-bit stage */
    .section .text.boot32, "ax"
    .code32
    .global _start
_start:
    cli
    cld
    movl $(kos_boot_stack_top - KERNEL_VMA), %esp
    movl %eax, kos_boot_magic       /* .data: survives the .bss clear */
    movl %ebx, kos_boot_info
    call serial32_init
    movl $msg_stage32, %esi
    call serial32_puts

    cmpl $MB2_BOOT_MAGIC, kos_boot_magic
    jne fail_magic

    /* .bss: zero it before anything lives there (stack frames are all popped) */
    movl $(kos_bss_start - KERNEL_VMA), %edi
    movl $(kos_bss_end - KERNEL_VMA), %ecx
    subl %edi, %ecx
    xorl %eax, %eax
    rep stosb

    /* CPUID: the ID flag in EFLAGS must be writable */
    pushfl
    popl %eax
    movl %eax, %ecx
    xorl $0x200000, %eax
    pushl %eax
    popfl
    pushfl
    popl %eax
    pushl %ecx
    popfl
    xorl %ecx, %eax
    jz fail_cpuid

    movl $0x80000000, %eax
    cpuid
    cmpl $0x80000001, %eax
    jb fail_long_mode
    movl $0x80000001, %eax
    cpuid
    testl $(1 << 29), %edx          /* LM */
    jz fail_long_mode
    movl $1, %eax
    cpuid
    testl $(1 << 6), %edx           /* PAE */
    jz fail_pae

    /* Page tables: one PD of 512 x 2 MiB = the first 1 GiB, reached from
     * PML4[0] -> PDPT[0] (identity) and PML4[511] -> PDPT_high[510] (KERNEL_VMA) */
    movl $kos_boot_pml4, %edi       /* NOLOAD: the loader need not zero them */
    movl $(4 * 4096 / 4), %ecx
    xorl %eax, %eax
    rep stosl
    movl $kos_boot_pd, %edi
    movl $0x83, %eax                /* present, writable, 2 MiB page */
    movl $512, %ecx
1:  movl %eax, (%edi)
    movl $0, 4(%edi)
    addl $0x200000, %eax
    addl $8, %edi
    loop 1b
    movl $kos_boot_pdpt, %eax
    orl $3, %eax
    movl %eax, kos_boot_pml4
    movl $kos_boot_pdpt_high, %eax
    orl $3, %eax
    movl %eax, kos_boot_pml4 + 511 * 8
    movl $kos_boot_pd, %eax
    orl $3, %eax
    movl %eax, kos_boot_pdpt
    movl %eax, kos_boot_pdpt_high + 510 * 8

    movl %cr4, %eax
    orl $(1 << 5), %eax             /* PAE */
    movl %eax, %cr4
    movl $kos_boot_pml4, %eax
    movl %eax, %cr3
    movl $EFER, %ecx
    rdmsr
    orl $(1 << 8), %eax             /* LME */
    wrmsr
    movl %cr0, %eax
    orl $0x80000001, %eax           /* PG | PE */
    movl %eax, %cr0

    lgdt gdt64_pointer
    ljmp $0x08, $long_mode_low

fail_magic:
    movl $msg_magic, %esi
    jmp fail32
fail_cpuid:
    movl $msg_cpuid, %esi
    jmp fail32
fail_long_mode:
    movl $msg_long_mode, %esi
    jmp fail32
fail_pae:
    movl $msg_pae, %esi
fail32:
    pushl %esi
    call serial32_puts
    popl %esi
    call vga32_puts
    movl $msg_halted, %esi
    call serial32_puts
2:  cli
    hlt
    jmp 2b

/* COM1, 115200 8N1, FIFO on; no interrupts. */
serial32_init:
    movw $COM1 + 1, %dx
    xorb %al, %al
    outb %al, %dx                   /* IER = 0 */
    movw $COM1 + 3, %dx
    movb $0x80, %al
    outb %al, %dx                   /* DLAB */
    movw $COM1 + 0, %dx
    movb $1, %al
    outb %al, %dx                   /* divisor 1 = 115200 */
    movw $COM1 + 1, %dx
    xorb %al, %al
    outb %al, %dx
    movw $COM1 + 3, %dx
    movb $0x03, %al
    outb %al, %dx                   /* 8N1 */
    movw $COM1 + 2, %dx
    movb $0xC7, %al
    outb %al, %dx                   /* FIFO */
    movw $COM1 + 4, %dx
    movb $0x0B, %al
    outb %al, %dx
    ret

/* ESI = NUL-terminated string */
serial32_puts:
    lodsb
    testb %al, %al
    jz 3f
    movb %al, %ah
    movw $COM1 + 5, %dx
4:  inb %dx, %al
    testb $0x20, %al
    jz 4b
    movw $COM1, %dx
    movb %ah, %al
    outb %al, %dx
    jmp serial32_puts
3:  ret

/* ESI = string, on the first line of the VGA text screen, white on red */
vga32_puts:
    movl $0xB8000, %edi
5:  lodsb
    testb %al, %al
    jz 6f
    cmpb $0x20, %al
    jb 5b                           /* skip CR/LF */
    movb $0x4F, %ah
    movw %ax, (%edi)
    addl $2, %edi
    jmp 5b
6:  ret

/* ---- 64-bit, low: on to the kernel's address */
    .code64
long_mode_low:
    movabsq $long_mode_entry, %rax
    jmp *%rax

/* ---- 64-bit stage, high */
    .section .text, "ax"
    .code64
long_mode_entry:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorw %ax, %ax
    movw %ax, %fs
    movw %ax, %gs
    leaq kos_boot_stack_top(%rip), %rsp     /* 16-byte aligned */
    xorl %ebp, %ebp
    movl kos_boot_magic, %edi       /* low .boot data: absolute, still identity mapped */
    movl kos_boot_info, %esi
    call kos_x86_64_main
7:  cli
    hlt
    jmp 7b

/* ---- data */
    .section .rodata.boot32, "a"
msg_stage32:   .asciz "KOS64: boot stage 32-bit\r\n"
msg_magic:     .asciz "KOS64: error: not started by a Multiboot2 loader\r\n"
msg_cpuid:     .asciz "KOS64: error: this CPU has no CPUID\r\n"
msg_long_mode: .asciz "KOS64: error: this CPU has no long mode (x86-64); use the i386 build\r\n"
msg_pae:       .asciz "KOS64: error: this CPU has no PAE\r\n"
msg_halted:    .asciz "KOS64: halted\r\n"

    .balign 8
gdt64:
    .quad 0
    .quad 0x00AF9A000000FFFF        /* 0x08: 64-bit code, ring 0 */
    .quad 0x00CF92000000FFFF        /* 0x10: data, ring 0 */
gdt64_end:
gdt64_pointer:
    .short gdt64_end - gdt64 - 1
    .long gdt64

    .section .data.boot32, "aw"
    .balign 4
    .global kos_boot_magic, kos_boot_info
kos_boot_magic: .long 0
kos_boot_info:  .long 0

    /* Boot page tables: low, outside .bss (cleared by hand above) */
    .section .bss.boot32, "aw", @nobits
    .balign 4096
kos_boot_pml4:      .skip 4096
kos_boot_pdpt:      .skip 4096
kos_boot_pdpt_high: .skip 4096
kos_boot_pd:        .skip 4096

    /* The boot stack: high .bss, mapped in the kernel's own space too */
    .section .bss
    .balign 16
kos_boot_stack:
    .skip 65536                     /* boot information and the early checks run on it */
    .global kos_boot_stack_top
kos_boot_stack_top:

    .section .note.GNU-stack, "", @progbits
