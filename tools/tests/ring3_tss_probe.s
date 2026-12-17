# Test-only iret/gate pair. The fixed payload has no inputs or syscall ABI.
.code32
.section .text
.global kos_tss_probe_enter, kos_tss_probe_gate
.extern kos_tss_probe_frame_va, kos_tss_probe_frame
kos_tss_probe_enter:
    movl %esp, saved_esp
    movl %cr3, %eax
    movl %eax, saved_cr3
    movw %fs, saved_fs
    movw %gs, saved_gs
    movl 4(%esp), %eax
    movl %eax, %cr3
    movl 8(%esp), %eax
    movl 12(%esp), %edx
    movl 16(%esp), %ecx
    pushl 20(%esp)
    pushl %edx
    pushl $2                  # IF=0, IOPL=0; not a general user return
    pushl %ecx
    pushl %eax
    iretl

kos_tss_probe_gate:
    cld
    movw %ss, %ax
    movw %ax, %ds
    movw %ax, %es
    movl %esp, kos_tss_probe_frame_va
    movl 0(%esp), %eax
    movl %eax, kos_tss_probe_frame
    movl 4(%esp), %eax
    movl %eax, kos_tss_probe_frame+4
    movl 8(%esp), %eax
    movl %eax, kos_tss_probe_frame+8
    movl 12(%esp), %eax
    movl %eax, kos_tss_probe_frame+12
    movl 16(%esp), %eax
    movl %eax, kos_tss_probe_frame+16
    movl saved_cr3, %eax
    movl %eax, %cr3
    movw saved_fs, %fs
    movw saved_gs, %gs
    movl saved_esp, %esp
    ret

.section .bss
.align 4
saved_esp: .skip 4
saved_cr3: .skip 4
saved_fs: .skip 2
saved_gs: .skip 2
.section .note.GNU-stack,"",@progbits
