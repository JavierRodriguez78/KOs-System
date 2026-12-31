# x86-64 exceptions, interrupts and the clock (#384)

Sixth step of the x86-64 port (tracker #378). The kernel takes every
vector through one frame, keeps a clock, and tells a program's fault apart
from its own: a Ring 3 fault ends the program and the kernel goes on; a
kernel fault is a panic with a full diagnosis on the serial console.

Code:
- `kernel/include/interrupts/x64_interrupts.hpp`: the decisions, pure
  (frame layout, routes, fault text, clock arithmetic);
- `kernel/arch/x86_64/boot/traps.S`: 256 stubs, the common entry/exit;
- `kernel/arch/x86_64/interrupts64.cpp`: IDT, dispatcher, panic, 8259,
  PIT, local APIC timer, the Ring 3 run;
- `kernel/arch/x86_64/vm64.cpp`: TSS (RSP0, IST1-4) and the program's space.

Tests: `kernel/tests/interrupts/test_x64_interrupts.cpp` (target
`interrupts64_tests`, in CI), and every `boot-test` / `uefi-boot-test` boot.

## Vectors

As on i386 (`kernel/arch/x86/hardware/interrupts/`, `smp.hpp`):

| Vector | Source | Route |
|---|---|---|
| 0x00–0x1F | CPU exceptions | user fault, kernel fault or fatal (below) |
| 0x20–0x2F | 8259 IRQ 0–15, remapped; only IRQ0 unmasked | IRQ: EOI to the 8259 (slave first); IRQ 7/15 checked against the in-service register (spurious: no EOI) |
| 0x20 | PIT channel 0, 100 Hz (divisor 11932, 99.998 Hz): the tick | |
| 0x40 | local APIC timer, periodic, calibrated against the PIT | local APIC EOI |
| 0xFF | local APIC spurious | counted, no EOI |
| other | — | counted and logged (first 8) |

All gates are DPL 0: an `int n` from Ring 3 is a #GP (system calls are
#385). IST stacks (TSS, from `vm64.cpp`), each above a guard page: IST1
#PF, IST2 #DF, IST3 NMI, IST4 #MC. A fault in Ring 3 enters on RSP0.

## The frame

`traps.S` pushes, for every vector, the error code (0 when the CPU pushes
none: all but 8, 10–14, 17, 21, 29, 30), the vector and the 15 general
registers; `kos::x64irq::Frame` is that layout (static_assert: 176 bytes).
`kos64_interrupt(Frame*)` may rewrite the CPU part; the exit always restores
the registers from the frame and `iretq`s.

## Routes

`Classify(vector, cs)`:

- **User fault**: an exception a task can cause (the i386 `IsTaskException`
  set: 0, 1, 3–7, 10–14, 16, 17, 19), raised in Ring 3. The running program
  ends (`KOS64: user fault: … program terminated, the kernel goes on`), the
  kernel resumes where it started it, the program's space is destroyed.
- **Kernel fault**: any exception in Ring 0, a reserved vector, or a task
  exception from Ring 3 with no program running.
- **Fatal**: NMI, #DF, #MC, from anywhere.

Kernel and fatal faults panic: the route, the fault in words, every
register, CR0–CR4, then halt. The text is built by `DescribeFault()`, so the
same fault gives the same bytes:

```
KOS64: kernel panic: kernel fault: #PF page fault (vector 14): page not present, read, Ring 0 at 0x0; RIP 0xffffffff8010e51e (Ring 0)
KOS64:   (a Ring 3 program was running: not its fault, the kernel stops)
KOS64:   RAX 0x0 RBX 0xffffe0000000df50 RCX 0x600000 RDX 0x3f8
KOS64:   RSI 0xa RDI 0x3f8 RBP 0xffffe0000000de30 RSP 0xffffe0000000de10
KOS64:   R8 0x202 R9 0x600000 R10 0xffffffff8012436c R11 0x0
KOS64:   R12 0x0 R13 0x0 R14 0x0 R15 0x0
KOS64:   RIP 0xffffffff8010e51e CS 0x8 RFLAGS 0x46 SS 0x0
KOS64:   CR0 0x80010011 CR2 0x0 CR3 0x14f000 CR4 0xa0
KOS64: halted
```

#PF errors read as present/not present, read/write, fetch, ring, reserved
bit, protection key; #GP/#TS/#NP/#SS as a selector (GDT/LDT/IDT, index,
external).

The VM probes of #383 recover nonfatal exceptions only: with a probe armed,
those exceptions are recorded and the probe resumes. NMI, #DF and #MC
always panic, even with an armed probe. The BIOS and UEFI self-tests exercise
vector 2 using a software interrupt (not a physical NMI).

## The clock

1. The 8259 is remapped to 0x20–0x2F, everything masked but IRQ0; the PIT
   runs at 100 Hz (mode 2); `sti`; 5 ticks must pass.
2. The local APIC (from the MMIO window of #383) is enabled with spurious
   vector 0xFF; its timer (divide by 16) is calibrated against a 50 ms PIT
   channel 2 one-shot polled on port 0x61 (no interrupt involved), then runs
   periodic on 0x40 at 100 Hz. i386's `calibrate_timer()` counts IRQ0 ticks
   instead; under QEMU TCG on a busy host that was off by up to 54% (late
   PIT interrupts are merged, the APIC counter is not).
3. Both are counted over the same 50 PIT ticks and must agree within 10%
   (`SameRate`): under TCG a busy host can still merge a tick of one and
   not the other.
4. A Ring 3 program runs with interrupts on (RFLAGS.IF in its frame); the
   PIT handler counts the ticks that interrupt Ring 3 and writes the count
   into the program's data page; at 10 it reads address 0: #PF from Ring 3,
   the user route, the program ends and its frames come back.
5. The clock must still advance afterwards; spurious and unexpected
   interrupts are reported.

## Self-tests (command line)

| Word | What happens |
|---|---|
| `kos64.selftest=ud2` | `ud2` in the kernel: panic (tested twice, same diagnosis) |
| `kos64.selftest=pf` | the kernel reads the empty low half: panic with CR2 |
| `kos64.selftest=kfault-in-program` | the PIT handler faults while a Ring 3 program runs: still a kernel panic, never the user route |

## Limits

- Several CPUs (#387, [x86_64-smp.md](x86_64-smp.md)): one IDT for all,
  a TSS with its own IST stacks per CPU, each AP's local APIC timer
  periodic on vector 0x40 at the BSP's calibration (it schedules that AP),
  every entry under the kernel lock, and a panic stops the other CPUs with
  an NMI. The 8259 and the PIT stay with the BSP.
- The 8259 for IRQs; the I/O APIC and MSI come with the drivers that need
  them. The TSC is not used.
- The Ring 3 program is the probe program of #383, not a loaded ELF (ELF64 programs: #386, x86_64-elf.md).
