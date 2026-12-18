# Benign entry points: test-only software notification and a peer loop.
.section .rodata
.global kos_ring3_fault_begin, kos_ring3_fault_return, kos_ring3_fault_end
.global kos_ring3_peer_begin, kos_ring3_peer_end
kos_ring3_fault_begin:
    int $0x81
kos_ring3_fault_return:
    jmp kos_ring3_fault_return
kos_ring3_fault_end:
kos_ring3_peer_begin:
    inc %ebx
    jmp kos_ring3_peer_begin
kos_ring3_peer_end:
.section .note.GNU-stack,"",@progbits
