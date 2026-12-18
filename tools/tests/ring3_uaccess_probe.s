# Benign entry point for the test image's kernel callback.
.section .rodata
.global kos_ring3_uaccess_begin, kos_ring3_uaccess_end
kos_ring3_uaccess_begin:
    int $0x82
1:
    jmp 1b
kos_ring3_uaccess_end:
.section .note.GNU-stack,"",@progbits
