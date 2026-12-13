


.set IRQ_BASE, 0x20

.section .text

.extern kos_int_handle
.extern kos_int_finish

# Every stub pushes its vector number and joins int_bottom. The frame the C
# handler sees (and the scheduler saves/restores) is, from low to high:
#   [gs fs es ds][edi esi ebp esp ebx edx ecx eax][vector][eip cs eflags]
# The vector travels on the stack (not in a global) so that several CPUs can
# take interrupts at the same time.


.macro HandleException num
.global _ZN3kos4arch3x863hardware10interrupts16InterruptManager19HandleException\num\()Ev
.global isr_ex_\num
_ZN3kos4arch3x863hardware10interrupts16InterruptManager19HandleException\num\()Ev:
isr_ex_\num:
    pushl $\num
    jmp int_bottom
.endm


.macro HandleInterruptRequest num
.global _ZN3kos4arch3x863hardware10interrupts16InterruptManager26HandleInterruptRequest\num\()Ev
.global irq_\num
_ZN3kos4arch3x863hardware10interrupts16InterruptManager26HandleInterruptRequest\num\()Ev:
irq_\num:
    pushl $\num + IRQ_BASE
    jmp int_bottom
.endm

# Vectors outside the PIC range (local-APIC timer)
.macro HandleVector num
.global vec_\num
vec_\num:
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
HandleException 0x08
HandleException 0x09
HandleException 0x0A
HandleException 0x0B
HandleException 0x0C
HandleException 0x0D
HandleException 0x0E
HandleException 0x0F
HandleException 0x10
HandleException 0x11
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

int_bottom:

    # register sichern
    pusha
    pushl %ds
    pushl %es
    pushl %fs
    pushl %gs

    # ring 0 segment register laden
    #cld
    #mov $0x10, %eax
    #mov %eax, %eds
    #mov %eax, %ees

    # C++ handler(vector, esp) returns the frame to resume (maybe another thread's)
    pushl %esp
    pushl 52(%esp)          # vector (after the 12 saved words and the esp just pushed)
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
    movl $16, %ecx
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
    add $4, %esp            # drop the vector

.global _ZN3kos4arch3x863hardware10interrupts16InterruptManager15InterruptIgnoreEv
.global interrupt_ignore
_ZN3kos4arch3x863hardware10interrupts16InterruptManager15InterruptIgnoreEv:
interrupt_ignore:

    iret


    # Mark stack as non-executable for the assembler/linker
    .section .note.GNU-stack,"",@progbits
