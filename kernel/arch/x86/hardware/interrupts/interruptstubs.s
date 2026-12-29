


.set IRQ_BASE, 0x20
.set KERNEL_DATA, 0x18
.set FRAME_VECTOR, 48
.set FRAME_CS, 60
.set KERNEL_FRAME_WORDS, 17
.set USER_FRAME_WORDS, 19

.section .text

.extern kos_int_handle
.extern kos_int_finish
.extern kos_smp_entry_gs

# Every stub pushes its vector number and joins int_bottom. The frame the C
# handler sees (and the scheduler saves/restores) is, from low to high:
#   [gs fs es ds][edi esi ebp esp ebx edx ecx eax][vector error][eip cs eflags]
# A frame from CPL3 also has [user_esp user_ss].
# The vector travels on the stack (not in a global) so that several CPUs can
# take interrupts at the same time.


.macro HandleException num, hw_error=0
.global _ZN3kos4arch3x863hardware10interrupts16InterruptManager19HandleException\num\()Ev
.global isr_ex_\num
_ZN3kos4arch3x863hardware10interrupts16InterruptManager19HandleException\num\()Ev:
isr_ex_\num:
    .if !\hw_error
    pushl $0
    .endif
    pushl $\num
    jmp int_bottom
.endm


.macro HandleInterruptRequest num
.global _ZN3kos4arch3x863hardware10interrupts16InterruptManager26HandleInterruptRequest\num\()Ev
.global irq_\num
_ZN3kos4arch3x863hardware10interrupts16InterruptManager26HandleInterruptRequest\num\()Ev:
irq_\num:
    pushl $0
    pushl $\num + IRQ_BASE
    jmp int_bottom
.endm

# Vectors outside the PIC range (local-APIC timer)
.macro HandleVector num
.global vec_\num
vec_\num:
    pushl $0
    pushl $\num
    jmp int_bottom
.endm


HandleException 0x00
HandleException 0x01
HandleException 0x02
HandleException 0x03
HandleException 0x04
HandleException 0x05
HandleException 0x06
HandleException 0x07
HandleException 0x08, 1
HandleException 0x09
HandleException 0x0A, 1
HandleException 0x0B, 1
HandleException 0x0C, 1
HandleException 0x0D, 1
HandleException 0x0E, 1
HandleException 0x0F
HandleException 0x10
HandleException 0x11, 1
HandleException 0x12
HandleException 0x13

HandleInterruptRequest 0x00
HandleInterruptRequest 0x01
HandleInterruptRequest 0x02
HandleInterruptRequest 0x03
HandleInterruptRequest 0x04
HandleInterruptRequest 0x05
HandleInterruptRequest 0x06
HandleInterruptRequest 0x07
HandleInterruptRequest 0x08
HandleInterruptRequest 0x09
HandleInterruptRequest 0x0A
HandleInterruptRequest 0x0B
HandleInterruptRequest 0x0C #Mouse Interruptor
HandleInterruptRequest 0x0D 
HandleInterruptRequest 0x0E
HandleInterruptRequest 0x0F
HandleInterruptRequest 0x31
HandleVector 0x40
HandleVector 0x41
HandleVector 0x42

# No IDT entry points here unless the fault-injection probe is enabled.
HandleVector 0x81
HandleVector 0x82

# Ring 3 syscall ABI (KOS_SC_VECTOR in <kos/user_syscall.h>).
HandleVector 0x83

int_bottom:

    # register sichern
    pusha
    pushl %ds
    pushl %es
    pushl %fs
    pushl %gs

    # User code controls DF and its saved segment registers. Restore a
    # flat kernel view before C/C++ and before accessing per-CPU state.
    cld
    movw $KERNEL_DATA, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    testl $3, FRAME_CS(%esp)
    jnz .Lrestore_cpu_gs
    # An NMI in the very short segment-restore window also needs kernel GS.
    movw %gs, %ax
    testw $3, %ax
    jnz .Lrestore_cpu_gs
    testw %ax, %ax
    jnz .Lhandle
    cmpb $0, _ZN3kos4arch3x863smp14g_percpu_readyE
    je .Lhandle
.Lrestore_cpu_gs:
    # Resolve the current processor from its LAPIC, never from user GS.
    call kos_smp_entry_gs
    testw %ax, %ax
    jnz .Lload_cpu_gs
.Lbad_cpu:
    cli
    hlt
    jmp .Lbad_cpu
.Lload_cpu_gs:
    movw %ax, %gs
.Lhandle:
    # C++ handler(vector, esp) returns the frame to resume.
    pushl %esp
    pushl FRAME_VECTOR+4(%esp)
    call kos_int_handle
    add $8, %esp
    # Switching to a thread of another program: load its page directory now,
    # off the old stack and before the new one (either may be private memory).
    cmpb $0, _ZN3kos4arch3x863smp14g_percpu_readyE
    je 1f
    movl %gs:40, %ecx       # PerCpu::pending_cr3
    test %ecx, %ecx
    jz 1f
    movl $0, %gs:40
    movl %ecx, %cr3
1:
    mov %eax, %esp          # switch stacks
    # The resumed thread's frame, built by the scheduler, goes onto its stack
    # now that the stack is mapped (esi, edi and ecx are popped from it below).
    cmpb $0, _ZN3kos4arch3x863smp14g_percpu_readyE
    je 2f
    movl %gs:44, %esi       # PerCpu::staged_frame
    test %esi, %esi
    jz 2f
    movl $0, %gs:44
    movl %esp, %edi
    movl $KERNEL_FRAME_WORDS, %ecx
    testl $3, FRAME_CS(%esi)
    jz .Lcopy_frame
    movl $USER_FRAME_WORDS, %ecx
.Lcopy_frame:
    cld
    rep movsl
2:
    call kos_int_finish     # the previous thread is off this CPU now

    # register laden
    pop %gs
    pop %fs
    pop %es
    pop %ds
    popa
    add $8, %esp            # drop vector and error code

.global _ZN3kos4arch3x863hardware10interrupts16InterruptManager15InterruptIgnoreEv
.global interrupt_ignore
_ZN3kos4arch3x863hardware10interrupts16InterruptManager15InterruptIgnoreEv:
interrupt_ignore:

    iret


    # Mark stack as non-executable for the assembler/linker
    .section .note.GNU-stack,"",@progbits
