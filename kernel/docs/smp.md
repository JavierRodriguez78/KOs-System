# Multiprocessor support in KOS

KOS starts every processor the firmware lists and runs threads on all of
them. `top` shows one meter per CPU, and programs can spread work over the
cores with worker threads:

```
root@kos:/# smpbench
smpbench: primes below 3000000, 4 CPU(s) online
  1 thread : 216816 primes in 2271 ms
  4 threads: 216816 primes in 599 ms  (speed-up x3.79)
```

(QEMU with `-smp 4`. `make run`-style targets and `make docker-run` give the
guest 4 CPUs by default: `cmake -DKOS_CPUS=N` or `make docker-run CPUS=N`
change it. Or give a VirtualBox VM
several processors, to try it.)

## What runs where

| CPU | Runs |
|-----|------|
| CPU 0 (bootstrap processor) | Every legacy interrupt (PIC: timer, keyboard, mouse, disk, NIC), the kernel's own threads (desktop, shells, services, network), and worker threads when it has time |
| CPUs 1..n-1 (application processors) | Their own idle thread (`idle-cpuN`) and worker threads created by programs |

Most of the kernel (window manager, terminals, file system, network stack)
was written for a single processor, so its threads keep `cpu_affinity = 0`
and never run on two CPUs at once. Worker threads (`kos_thread_create`) may
run on any CPU. Moving more of the kernel to other CPUs means making each
subsystem safe for parallel use first.

## Commands

| Command | Notes |
|---------|-------|
| `smpbench [N] [-t threads]` | Counts the primes below N (default 3000000) with 1 worker thread, then with one per CPU, and prints the speed-up and the blocks each worker took. |
| `smpbench -s SECONDS` | Keeps every CPU busy for that long (watch the desktop CPU meter), then exits without waiting: the kernel ends the workers. |
| `top` | One meter per CPU (two per row past 4), `CPU` column (processor each thread runs on), per-thread `CPU%` relative to one CPU (threads add up to n x 100%). `F6` can sort by `PROCESSOR`. |
| Desktop CPU widget | Total `CPU:` plus, with more than one CPU, one meter per core (number, load and history; 2 per row, 4 per row without the percentage past 8 cores). The widget grows with the core count and the desktop work area moves down to match. |
| `lscpu` | `CPU(s)` and `On-line CPU(s) list` from the processors the kernel started. |

## Program interface (`lib/libc/proc.h`)

```c
int32_t  kos_cpu_count(void);                          // processors running threads
int32_t  kos_cpu_stats(kos_cpu_t* out, int32_t max);   // busy/idle ticks per CPU
uint32_t kos_thread_create(kos_thread_fn fn, void* arg, int32_t cpu);  // KOS_CPU_ANY or a CPU index
int32_t  kos_thread_join(uint32_t tid);
uint32_t kos_atomic_add(volatile uint32_t* p, uint32_t v);   // lock xadd, returns the old value
uint32_t kos_atomic_xchg(volatile uint32_t* p, uint32_t v);
```

A worker runs `fn(arg)` in parallel with the program's main thread. It must
only compute and use the atomics: printing, files and the network are not
safe from other CPUs and stay in the main thread. Workers still running when
the program returns are terminated before its memory is reused.
`kos_proc_t` reports each thread's `cpu` and `affinity`.

## How it works

### Discovery

`smp::Detect()` (called from `InitCore`, right after the heap) looks for the
ACPI RSDP in the EBDA and in `0xE0000-0xFFFFF`, follows the RSDT/XSDT to the
MADT ("APIC") and records the enabled local APICs and the local APIC address.
Tables above the 64 MiB identity map are mapped temporarily. Without ACPI the
system runs on one CPU. Only legacy-BIOS boots are covered (the Multiboot2
ACPI tags of UEFI boots are not read yet).

### Start-up

`smp::StartAps()` runs on CPU 0 once multitasking is up (from `kernel_main`):

1. Builds a GDT with one data segment per CPU whose base is that CPU's
   `PerCpu` entry, and loads it. From then on `%gs` selects the running CPU's
   data: `CurrentCpu()` is `movl %gs:0`. The scheduler sets `%gs` for the CPU
   whenever it resumes a thread, so threads can move between CPUs.
2. Maps and enables the local APIC of CPU 0 and calibrates the local-APIC
   timer against the PIT (10 ticks), giving the count for a 10 ms period.
3. Copies `ap_trampoline.s` to physical `0x8000` and, for each other CPU,
   creates its idle thread (whose stack is the start-up stack), fills the
   trampoline's parameter block (CR0/CR3/CR4, kernel GDT/IDT, stack, entry)
   and sends INIT, INIT de-assert and up to two STARTUP IPIs (vector `0x08`).
4. The AP runs the trampoline: real mode, then protected mode with a temporary
   flat GDT, then the kernel's paging, GDT and IDT, then `ap_main(cpu)`. There
   it loads its `%gs`, enables its local APIC with a periodic timer on vector
   `0x40` (100 Hz), adopts its context as the idle thread and reports online.

### Scheduling

There is one set of ready queues for all CPUs, protected by a spinlock taken
with interrupts disabled. Each CPU has its own current thread.

- CPU 0 ticks from the PIT (IRQ 0): it advances the global tick and wakes
  sleeping threads. The other CPUs tick from their local-APIC timer and only
  account time and preempt.
- A CPU picks the best ready thread that its affinity allows (`cpu_affinity`
  is the CPU index or -1 for any).
- `on_cpu` marks a thread that is running, or whose stack is still in use
  after a switch. Nobody else may pick it until the interrupt stub has moved
  to the next thread's stack and called `kos_int_finish()`
  (`Scheduler::FinishSwitch`). That is also when a terminated thread is
  queued for reaping, so its stack is never freed while in use.
- Killing or suspending a thread that runs on another CPU sets
  `kill_pending` / `suspend_pending`. That CPU switches it out at its next
  tick, and `FinishSwitch` completes the request.
- Busy and idle ticks are counted per CPU (`PerCpu::busy_ticks`,
  `idle_ticks`) for `top`, `kos_cpu_stats` and the desktop CPU meter.

### Interrupts

The interrupt stubs push the vector number on the stack instead of storing it
in a global, so several CPUs can take interrupts at the same time. The frame
is now `[gs fs es ds][pusha][vector][eip cs eflags]`. The nesting depth of
hardware interrupts is per CPU (`PerCpu::irq_depth`). The local-APIC timer
is acknowledged with a local-APIC EOI, and PIC interrupts with the PIC.

A switch to a thread of another program also changes the page directory.
The scheduler only records it (`PerCpu::pending_cr3`, offset 40) and builds
the resumed thread's frame in a per-CPU buffer (`PerCpu::staged_frame`,
offset 44). The stub loads CR3 after it leaves the old stack, switches to the
new one and copies the frame there: either stack may be private memory of its
program (see [processes.md](processes.md)).

### TLB

Every program has its own page directory (see `docs/processes.md`); a
thread switch to another program loads it. Every mapping change bumps
`smp::g_tlb_generation`. A CPU whose TLB is older reloads CR3 before it runs
another thread (and at each tick), so a program's workers on other CPUs see
its new pages.

### Syscall table

The kernel's table of entry points for programs lives at the fixed address
`0x00100000`. `linker.ld` now reserves 1 KiB for it ahead of the multiboot
headers. Before, the growing table was overwriting the first bytes of kernel
code (`app_ifconfig`). A `static_assert` keeps it within that space.

## Files

| File | Role |
|------|------|
| `arch/x86/hardware/cpu/smp.hpp/.cpp` | Discovery, per-CPU data, local APIC, AP start-up, spinlock |
| `arch/x86/hardware/cpu/ap_trampoline.s` | Real-mode to protected-mode start-up code for the APs |
| `src/process/scheduler.cpp` | Multi-CPU scheduler, `kos_int_finish` |
| `arch/x86/hardware/interrupts/interruptstubs.s` | Re-entrant stubs, vector `0x40`, CR3 and frame hand-over on a switch |
| `src/process/timer.cpp` | `CpuTimerHandler` (AP tick) |
| `src/lib/syscall_table_init.cpp` | `kos_cpu_*`, `kos_thread_*`, ending a program's workers |
| `application/smpbench.c` | Parallel prime counting benchmark |
