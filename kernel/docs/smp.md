# Multiprocessor support in KOS

KOS starts every processor the firmware lists and runs threads on all of
them. Programs run on whichever CPU is free: several programs at once each
get a core of their own. `top` shows one meter per CPU, and a program can
also spread its own work over the cores with worker threads:

```
root@kos:/# smpbench
smpbench: primes below 3000000, 4 CPU(s) online
  1 thread : 216816 primes in 2271 ms
  4 threads: 216816 primes in 599 ms  (speed-up x3.79)
```

Programs on separate CPUs (QEMU, `-smp 4`): three `cube3d` started from
three terminals run on CPUs 1, 2 and 3 at about 90 fps each, while CPU 0
keeps the desktop. Before, all three shared CPU 0 with it.

(QEMU with `-smp 4`. `make run`-style targets and `make docker-run` give the
guest 4 CPUs by default: `cmake -DKOS_CPUS=N` or `make docker-run CPUS=N`
change it. Or give a VirtualBox VM
several processors, to try it.)

## What runs where

| CPU | Runs |
|-----|------|
| CPU 0 (bootstrap processor) | Every legacy interrupt (PIC: timer, keyboard, mouse, disk, NIC), the kernel's own threads (desktop, shells, services, network), the kernel services programs call (see below), and programs when no other CPU is free |
| CPUs 1..n-1 (application processors) | Their own idle thread (`idle-cpuN`), programs and their worker threads |

Most of the kernel (window manager, terminals, file system, network stack)
was written for a single processor, so its threads keep `cpu_affinity = 0`
and never run on two CPUs at once. Programs are different:

- **A legacy program runs on any CPU.** The legacy loader sets its
  thread's affinity to -1 while the program's code runs (loading it and
  cleaning up after it stay on CPU 0). **Protected (Ring 3) programs do
  not:** the launcher of every `/bin` program (`run_isolated_program`)
  starts it pinned to CPU 0, and so do the browser's renderers. Only
  `cpuload` and `smpbench` place their workers on other CPUs, by explicit
  affinity. See [the baseline](#measuring-how-work-spreads). Its worker threads (`kos_thread_create`) also run on any
  CPU, or on the one they ask for.
- **Kernel services move it to CPU 0 for the call.** Entry points that use
  single-CPU kernel code (printing, keys, files, `exec`, the network,
  process lists, creating threads) are wrapped in `OnCpu0`
  (`include/process/cpu0.hpp`): the thread's affinity becomes 0, it
  yields, CPU 0 picks it up, and when the call returns its affinity is
  restored. This also makes those calls safe from worker threads.
- **Some calls run where the caller is.** Already safe on any CPU: the
  clock, `sleep_ms`, CPU counts and statistics, the memory figures, the
  program's arguments, the graphics API (`<kos/gfx.h>`, under its spinlock)
  and the 3D renderer (`<kos/gfx3d.h>`, which only touches the caller's
  memory). A program that mostly computes and draws therefore stays on
  its CPU; one that prints all the time spends much of it on CPU 0.

Moving more of the kernel off CPU 0 means making each subsystem safe for
parallel use first.
[smp-affinity.md](smp-affinity.md) lists every place that creates a thread,
its affinity and why (#321).

## Commands

| Command | Notes |
|---------|-------|
| `smpbench [N] [-t threads]` | Counts the primes below N (default 3000000) with 1 worker thread, then with one per CPU, and prints the speed-up and the blocks each worker took. |
| `cpustat sched` | The scheduler's counters per CPU (see [Measuring](#measuring-how-work-spreads)) |
| `smpbench -s SECONDS` | Keeps every CPU busy for that long (watch the desktop CPU meter), then exits without waiting: the kernel ends the workers. |
| `top` | One meter per CPU the firmware listed (`off` when it is not scheduling, so an offline CPU never reads as idle), a `Ready` line (mean ready threads each CPU may run over the interval), and per own process `CORE` (CPU running it, else the last one; `-` before its first run), `AFF` (`any`, `mig` or the one allowed CPU) and `CPU%` relative to one CPU (threads add up to n x 100%). `top -n N` prints the same per CPU as a `CPU BUSY% READY STATE` table (`running`, `idle`, `offline`). See [Per-CPU view](#per-cpu-view-in-top-ps-and-threads). |
| `ps`, `threads` | Own Ring 3 processes / threads with `CORE` and `AFF` as in `top`. |
| Desktop CPU widget | Total `CPU:` plus, with more than one CPU, one meter per core (number, load and history; 2 per row, 4 per row without the percentage past 8 cores). The widget grows with the core count and the desktop work area moves down to match. |
| `lscpu` | `CPU(s)` and `On-line CPU(s) list` from the processors the kernel started. |

## Measuring how work spreads

`cpustat sched` (#320) prints the scheduler's counters per CPU, and the
recorder (`cpustat record S`) writes them to the serial port once a second.
They come from `SCHED_STATS` (112, `kos/sched_stats.h`): counts only, no
task IDs or names. Every counter is cumulative since boot; a measurement
takes the difference of two readings.

| Field | Meaning |
|-------|---------|
| `state` | `online`, or `detected` for a CPU the firmware lists that is not scheduling (not started, or failed to start) |
| `busy`, `idle` | Timer ticks: which thread ran at each tick. This is what `top`, `cpustat` and the desktop meter show |
| `halted` | TSC cycles the idle loop spent in `HLT`, from the instruction to the interrupt that ends it (`smp::IdleHalt`, `NoteHardwareInterrupt`). Measured, not sampled: busy = 1 − halted / elapsed TSC |
| `switches`, `runs` | Context switches on the CPU, and those to a thread other than its idle thread |
| `migrations_in` | Runs of a thread that last ran on another CPU (a thread's first run off CPU 0 counts too) |
| `samples`, `eligible`, `ready_pinned` | At every tick, before that tick's wake-ups: ready threads this CPU may run, and of them those only it may run |
| `stranded` | At the idle ticks: ready threads this CPU may not run, that is, work waiting for another CPU while this one has nothing to do |
| `wake_local`, `wake_remote` | Threads this CPU made ready (woke, resumed) that may run on it, or must run elsewhere |
| `ipi_sent`, `ipi_received` | Wake-up IPIs (vector `0x41`) |
| `affinity_moves`, `handovers` | Threads that left the CPU for their affinity (kernel services moving to CPU 0), and free threads preempted on this CPU that were placed on a less loaded one (#323; before, free threads CPU 0 handed to an idle CPU) |
| `placed` | Threads placed on this CPU (#322): free threads that were created or woke up, and Ring 3 programs placed at start (see [Placement](#placement)) |
| `pinned_kernel`, `pinned_program`, `running`, `free_*` | A census at the reading: live threads only this CPU may run (kernel threads; threads of programs, with their own address space), what the CPU runs, and threads any CPU may run |

`tools/smp_baseline.py ISO SEED` boots with 1, 2 and 4 vCPUs, in text mode
and on the desktop, and measures windows from the recorder's readings,
without typing during them: idle; `cpuload N` (one Ring 3 process per
CPU, each placed at start since #322 and free to move since #324; pinned
round-robin before);
`smpbench` (one Ring 3 worker per
CPU); a `kcc-user` compile; and one CPU-bound program started like every
`/bin` program (`run-kcc-user`) for 10 s. `smpbench` and the compile last
less than a second, so they are measured over the readings around them.
With `--check` it fails unless every online CPU is busy in the `cpuload`
windows and no CPU's count of pinned kernel threads changed (#322).

### Baseline (2026-12-27, QEMU TCG)

"Waiting" is `stranded` per idle tick of CPUs 1 and up: on average, that
many ready threads wait for CPU 0 at each moment one of them is idle.

| Setup | Window | CPU 0 busy, measured (ticks) | CPUs 1+ busy, measured | Waiting | CPU 0 runs/s |
| --- | --- | --- | --- | --- | --- |
| 1 vCPU, text mode | idle | 2.8 % (0.0 %) | — | — | 507 |
| 1 vCPU, text mode | program | 100 % (100 %) | — | — | 310 |
| 1 vCPU, desktop | idle | 18.3 % (9.9 %) | — | — | 639 |
| 2 vCPU, text mode | idle | 3.1 % (0.0 %) | 0.5 % | 0.10 | 501 |
| 2 vCPU, text mode | cpuload | 100 % (100 %) | 100 % | no idle ticks | 310 |
| 2 vCPU, text mode | smpbench | 63.4 % (62.0 %) | 27.2 % | 2.11 | 317 |
| 2 vCPU, text mode | kcc-user | 65.7 % (50.0 %) | 0.6 % | 2.21 | 306 |
| 2 vCPU, text mode | program | 99.5 % (99.5 %) | 0.8 % | 3.50 | 303 |
| 2 vCPU, desktop | idle | 17.7 % (9.2 %) | 0.6 % | 1.00 | 637 |
| 2 vCPU, desktop | cpuload | 100 % (100 %) | 100 % | no idle ticks | 552 |
| 4 vCPU, text mode | idle | 3.2 % (0.1 %) | 0.4–0.5 % | 0.11 | 501 |
| 4 vCPU, text mode | cpuload | 100 % (100 %) | 100 % | no idle ticks | 310 |
| 4 vCPU, text mode | smpbench | 52.0 % (49.0 %) | 9.8–17.2 % | 1.85 | 361 |
| 4 vCPU, text mode | kcc-user | 66.1 % (51.5 %) | 0.7–0.8 % | 2.51 | 302 |
| 4 vCPU, text mode | program | 98.5 % (98.4 %) | 0.3–0.5 % | 3.46 | 305 |
| 4 vCPU, desktop | idle | 18.4 % (9.3 %) | 0.3–0.6 % | 1.08 | 638 |
| 4 vCPU, desktop | cpuload | 100 % (100 %) | 100 % | no idle ticks | 533 |

Census after each run: every one of the 5 kernel threads that are pinned
(7 with the desktop) and every program is on CPU 0; 3 kernel threads are
free; CPUs 1 and up hold only `cpuload` workers.

What it shows:

- **CPUs 1 and up are really idle; the view is not at fault.** Their
  measured halted time agrees with their ticks (within 1 %). All 4 CPUs
  start and stay online.
- **The work waits for CPU 0 because of affinity, not for lack of it.**
  One CPU-bound program fills CPU 0 while 3.5 ready threads, on average,
  wait for it and CPUs 1–3 idle. On the idle desktop about one thread is
  always waiting for CPU 0. Programs started from `/bin` are pinned to
  CPU 0 (`run_isolated_program`, `UserElf::Start(..., cpu = 0)`), and the
  system's own threads are too.
- **Explicit placement works.** `cpuload` (round-robin affinity) keeps
  every CPU at 100 %. `smpbench` pins one worker per CPU too; worker 0
  shares CPU 0 with the system's threads, so the others finish first
  and wait.
- **The tick view underestimates CPU 0.** Idle, CPU 0 runs about 500
  threads a second that wake on the tick and sleep again before the next
  one: 0 % in ticks, 3 % measured; on the desktop 9 % against 18 %. `top`
  and the desktop meter therefore show less load on CPU 0 than it has.
- **Wake-ups.** Threads woken from sleep are made ready by CPU 0's tick
  (`ProcessSleepingTasks`) and no IPI is sent: a thread that may run
  elsewhere waits for that CPU's next tick. Today almost every woken
  thread is pinned to CPU 0 (`wake_remote` near 0), so this matters once
  threads are placed elsewhere (#322).
- **One thread is not split.** On 1 vCPU every window is CPU 0 alone, and
  the same program takes one CPU on 4.

These are the starting points of #321 (which pinned threads must stay
pinned) and #322 (placing new and woken threads on idle CPUs).

### After placement (#322, 2026-12-28, QEMU TCG, 4 vCPU)

`smp_baseline.py --check` passes with 1 and 4 vCPUs, text mode and
desktop: in the `cpuload` windows every CPU is 100 % busy (measured), one
worker per CPU (the fourth on CPU 0 once CPUs 1–3 each hold one), and the
pinned kernel threads per CPU are the same at the first and last reading
(5 on CPU 0 in text mode, 7 on the desktop, none elsewhere).

- **Free kernel threads go to idle CPUs, with an IPI.** Idle, CPUs 1–3
  were placed 8–36 threads in 9 s (`cpu-adaptive`, `cpu-experience`,
  `cpu-learn` waking up), and each placement arrived as a wake-up IPI
  (`ipi_received` equal to `placed`) instead of waiting for a tick.
- **Unchanged until #324:** one CPU-bound `/bin` program and a `kcc-user`
  compile still fill CPU 0 while 3.5 and 2.5 threads wait for it: they and
  the threads waiting are pinned to CPU 0.

## Regression matrix

#326. `tools/smp_matrix.py PROBE_ISO ISO SEED` runs both parts with 1, 2
and 4 vCPUs (or `KOS_QEMU_CPUS`) and writes `smp-matrix.json` and
`smp-matrix.md`; `make smp-matrix` (in a `-DKOS_SMP_BALANCE_TEST=ON` build)
runs the first part alone.

- **Kernel threads**, the probe below (`tools/tests/smp_balance_probe.hpp`),
  3 boots per CPU count: independent loads (`steady`), explicit affinity
  (`pinned`), wake-ups (`burst`, `ring`, `latency`), priorities
  (`priority`), interactive latency (`latency`) and recovery at exit
  (`exit`).
- **Ring 3**: `tools/smp_baseline.py`'s windows (idle, `cpuload`,
  `smpbench`, `kcc-user`, one CPU-bound program) in text mode and on the
  desktop, and its placement check.

### Thresholds

Fixed before measuring. Per run (`tools/smp_balance_test.py`):

| Phase | Check |
| --- | --- |
| every phase | no unit lost (no thread ran on two CPUs at once), every thread ended, every thread made progress |
| `burst`, `steady`, `pinned`, `latency` | the least served thread got at least a quarter of the most served; with more than one CPU, every CPU made progress |
| `pinned` | a pinned thread never ran on another CPU (`strays=0`) |
| `priority` | `PRIORITY_HIGH` threads did at least 4 times the work of `PRIORITY_NORMAL` ones, and every normal thread ran |
| `latency` | at least 100 wake-ups; none took more than 20 ms (two ticks) from `UnblockTask` to running |
| `exit` | no probe thread alive; CPUs 1 and up at least 90 % idle in the second after |
| migrations | per thread and second at most 4 (`burst`, `pinned`, `latency`), 2 (`steady`), 10 (`priority`); in `ring`, at most 0.1 per pass of the token |

Across the runs (medians, `tools/smp_matrix.py`): `steady` work with N CPUs
at least 0.6 × N times the work with one; at least 0.75 times the
reference's (`tools/smp_matrix_reference.json`, written with
`--write-reference`); wake-up p95 at most 5 ms and at most max(2 × the
reference's, the reference's + 0.5 ms).

A check that fails with 1 vCPU too is reported as such: one CPU cannot
show that SMP fails.

Two thresholds changed after the first runs, both for the measurement,
not the kernel: the ring's migrations were bounded per thread and second
(#323's 25, set with 4 vCPUs), which with 2 threads per CPU follows how
fast the token goes round; they are bounded per pass instead. And the p95
was a per-run limit of 2 ms: under QEMU TCG a wake-up on another CPU is an
IPI to another host thread, and one run's p95 went from 0.1 to 3 ms with
the host's other load (a trace of the slow wake-ups showed the target CPU
running a `PRIORITY_NORMAL` spinner, as expected, and the IPI sent: the
wait was the host's). Per run only the maximum is checked, which a
wake-up left for a tick would exceed.

### Results (2026-12-28, QEMU TCG, 8-core host)

Kernel threads, medians of 3 runs, all 9 runs passing:

| vCPU | `steady` work (4 s) | Migrations per thread·s, `burst` / `steady` | HIGH : NORMAL work | Wake-up p50 / p95 / max | Idle after (CPUs 1+) |
| --- | --- | --- | --- | --- | --- |
| 1 | 21 809 | 0 / 0 | 40 | 16 µs / 43 µs / 2.2 ms | — |
| 2 | 54 104 | 0.81 / 0 | 15 | 99 µs / 1.3 ms / 9.9 ms | 100 % |
| 4 | 95 452 | 2.19 / 1.06 | 14 | 89 µs / 2.1 ms / 11.1 ms | 100 % |

`pinned`: no unit of a pinned thread on another CPU in any run. With
1 vCPU `steady` also shares CPU 0 with the system's threads, so 2 and 4
vCPUs do more than 2 and 4 times its work.

Ring 3, compared with the [baseline](#baseline-2026-12-27-qemu-tcg) (4
vCPU, text mode; the placement check passes at every count):

| Window | Baseline (#320) | Now |
| --- | --- | --- |
| `cpuload` | every CPU 100 % (round-robin affinity) | every CPU 100 %, one worker per CPU, placed |
| one CPU-bound program | CPU 0 98.5 %, CPUs 1–3 0.3–0.5 %, 3.5 threads waiting for CPU 0 | CPU 1 97.8 %, CPU 0 3.2 %, none waiting on CPU 0 |
| desktop `cpuload` | every CPU 100 % | every CPU 100 % |

The program migrates (#324) and its CPU 0 services move to CPU 0 for the
syscall alone ([below](#cpu-0-services-the-syscall-moves-first)); CPU 0
keeps the system's threads.

### Limitations

- QEMU TCG only: the physical test of #326 waits for a test PC. Throughput
  varies ±15 % with the host's load; compare runs on a quiet host (`docker
  pause` other emulators) and several of them.
- CPU 0 remains the CPU of the kernel's single-CPU services (terminals,
  FAT32/ATA, window manager and composition, audio, network). Work that is
  mostly those services cannot spread: `cube3d --software` now renders off
  CPU 0 (53 → 4 ms a frame) but its frame rate stays bound by the
  desktop's composition on CPU 0.
- Ring 3 migration (#324) is opt-in: `cpuload`, the renderer and every
  `/bin` program use it; programs started otherwise stay on their CPU.
- `smp_baseline.py`'s windows are text-mode scripted sessions; interactive
  latency is measured for kernel threads only (the probe), not for input
  events through the desktop.

## Program interface (`lib/libc/proc.h`)

```c
int32_t  kos_cpu_count(void);                          // processors running threads
int32_t  kos_cpu_stats(kos_cpu_t* out, int32_t max);   // busy/idle ticks per CPU
uint32_t kos_thread_create(kos_thread_fn fn, void* arg, int32_t cpu);  // KOS_CPU_ANY or a CPU index
int32_t  kos_thread_join(uint32_t tid);
uint32_t kos_atomic_add(volatile uint32_t* p, uint32_t v);   // lock xadd, returns the old value
uint32_t kos_atomic_xchg(volatile uint32_t* p, uint32_t v);
```

A worker runs `fn(arg)` in parallel with the program's main thread. It may
call the same services as the main thread (those that need CPU 0 take it
there), but they all go through CPU 0 one at a time: workers should mostly
compute. Workers still running when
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
- CPU 0 leaves threads that may run anywhere to the other CPUs: while one
  of them is idle, CPU 0 does not pick such a thread (unless it was placed
  on CPU 0), and if it is running one (back from a kernel service) it
  hands it over at its next tick.
- Free threads that are created, wake up or are preempted are placed
  (#322, #323, below).
- A thread whose affinity no longer allows the CPU it is on yields
  (`Scheduler::SetCurrentAffinity`). Once off its stack (`FinishSwitch`),
  the CPU that should take it gets a wake-up IPI (vector `0x41`) instead of
  waiting for its next tick: CPU 0 for a kernel service, or an idle CPU for
  a thread CPU 0 hands over. On that IPI a CPU switches if it is idle or
  the waiting thread has a higher priority; otherwise at the end of the
  slice.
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
- Priorities are strict, with slices so that lower ones still run: a
  thread's slice (20, 15, 10, 5 and 3 ticks from `PRIORITY_CRITICAL` to
  `PRIORITY_IDLE`) is spent only while it runs. A preempted thread keeps
  what is left; one that waited (blocked, slept, created) starts a whole
  one. Switched out with its slice spent, a thread is marked
  `slice_spent` and comes after every other ready thread, whatever their
  priority, until a less important thread has run on its CPU
  (`Scheduler::TakeTurnLocked`) or nothing else is ready. Before #326 the
  slice was refilled at every resume: on CPU 0, whose services wake at
  every tick and preempt whatever runs, a busy `PRIORITY_HIGH` thread never
  reached the end of its slice, and the `PRIORITY_NORMAL` threads there did
  not run at all (the regression matrix found it: 0 units in 4 s).

### Placement

#322, `process/placement.hpp` (checked on the host by
`tools/tests/smp_placement_test.cpp`). When a thread free to run on any CPU
is created or wakes up (`AddToReadyQueue`, any state but a preempted
thread going back), the scheduler counts each online CPU's load under its
lock: 1 if it runs something other than its idle thread, plus the ready
threads that will run there (pinned to it or placed on it). Then:

1. An idle CPU: the one the thread last ran on if it is idle (warm
   cache), else the lowest-numbered idle CPU other than CPU 0. CPU 0 gets
   every legacy IRQ and the CPU 0 services, so it is chosen only when no
   other CPU is idle.
2. Otherwise the least loaded CPU (ties: CPU 1 first, CPU 0 last), but
   the CPU it last ran on while that one's load is at most one more.

The thread remembers that CPU (`placed_cpu`) while it is ready, and the
CPU gets a wake-up IPI if it will take it (idle, or running a less
important thread), instead of waiting for its next tick. That covers the
wake-ups CPU 0's tick makes for sleeping threads. The same IPI goes to the
CPU of a pinned thread that wakes up. While the chosen CPU is about to
take the thread the others leave it; if that CPU is busy any CPU may run
it.

### Rebalancing ready threads

#323. There is still one set of ready queues: what was wrong was which
thread a CPU picks and who is told, not the queue. Measured with the probe
below, 4 vCPUs and 8 free threads, before: a thread that sleeps a tick
between short bursts moved to another CPU at about 60 % of its wake-ups,
and threads computing without pause at about 7 slices a second, all with
the work done and no thread starved.

- **Preempted threads.** At the end of its slice a free thread goes back
  to the queue with no place, and the CPU it leaves places it once off its
  stack (`FinishSwitch`): it stays there unless another CPU is strictly
  less loaded (`placement::ChooseCpuToRequeue`, its own load not counted),
  and that CPU gets the wake-up IPI if it will take it. After a move the
  loads are level, so it does not bounce back. A rebalancing happens at
  most once per slice and thread. Before, any CPU took it, and only CPU 0
  told an idle CPU.
- **Which thread a CPU picks.** Within a priority, a CPU takes its own
  threads first, FIFO: pinned to it, placed on it, or placed nowhere. A
  free thread placed on a CPU that is busy with something at least as
  important is taken by another CPU only when that one has nothing of its
  own at that priority: that is the rebalancing of ready work, done by a
  CPU that would otherwise idle or run less important work. Priorities
  come first as before; a running thread is never taken.
- **Wake-ups at one tick.** CPU 0's tick wakes the sleeping threads that
  are due in two rounds: first those whose placement is their last CPU,
  then the others. One by one in list order, the second of two threads
  that share a CPU took the CPU of a thread later in the list, which then
  moved too.
- **Woken on its own stack.** A thread woken while its CPU is still
  switching off it was placed, but its CPU could not take it yet:
  `FinishSwitch` sends that CPU the IPI again.
- Excluded: pinned threads, running threads (`on_cpu`), and threads with
  a kill or suspend pending (`FinishSwitch` handles those first).

`BlockCurrentTaskUnless(word, value)` blocks the current thread unless
`*word == value`, checked under the scheduler's lock, so a waker that
stores the value and then calls `UnblockTask` cannot be missed (with
`BlockCurrentTask` it can, if the wake comes between the check and the
block).

#### The probe

`-DKOS_SMP_BALANCE_TEST=ON` builds `tools/tests/smp_balance_probe.hpp`
into the boot; `make smp-balance-test` (`tools/smp_balance_test.py ISO
[--runs N] [--json FILE]`) boots it with 1, 2 and 4 vCPUs. Each phase runs
2 × CPUs free kernel threads for 4 s: `burst` (a short computation, then
sleep one tick), `ring` (a token passed round the threads, each blocked
until it holds it) and `steady` (computation only); #326 added `pinned`,
`priority`, `latency` and the `exit` line. #323's checks: no unit lost
from a thread's own non-atomic counter against an atomic total (a thread
run on two CPUs at once loses some), every thread ended, none starved (in
`burst` and `steady` the least served got at least a quarter of the most),
every CPU made progress, and migrations per thread and second at most 4
(`burst`), 25 (`ring`) and 2 (`steady`). The current thresholds are in
[Regression matrix](#regression-matrix).

4 vCPUs, QEMU TCG, three runs each, 2026-12-28 (migrations in 4 s, 8
threads; work varies ±15 % from run to run with the host's load):

| Phase | Before: migrations | After: migrations | Least / most served |
| --- | --- | --- | --- |
| burst | 1921–1965 | 36–61 | 400 / 400 both |
| ring | 60–97 | 63–212 | equal both (the ring serves in turn) |
| steady | 241–245 | 2–8 | 0.73–0.83 before, 0.79–0.94 after |

No unit lost and no thread stuck in any run, before or after; with 1 vCPU
nothing migrates.

Pinned threads are never moved. A Ring 3 program stays on one CPU (#107),
so for it placement happens once: `UserElf::Start` with
`affinity::kPlaceAtStart` pins it to the CPU placement chooses then. As
the choice is for life, the load counted is not the moment's but the live
Ring 3 threads already pinned to each CPU (the creating program not
counted): a CPU 0 service that is ready for a millisecond would otherwise
send the fourth of four workers to CPU 1 and leave CPU 0 idle. Same rule
for ties: CPU 1 first, CPU 0 last. Only programs whose syscalls are all
safe on any CPU are started that way: the `cpuload` workers and the
browser's renderer (`kernel/docs/smp-affinity.md`). Every other `/bin`
program stays on CPU 0 until #324.

### Ring 3 migration

#324, opt-in: `UserElf::Start` / `CreateUserTask` with
`affinity::kMigrate` places the program at start like `kPlaceAtStart`, and
the thread (`Thread::migratable`) may then move between CPUs. The rule
keeps every invariant #107 relies on:

- **While it runs it is pinned to its CPU** (`NoteRunLocked` sets
  `cpu_affinity` to it): `uaccess` (`CurrentUserDirectory`), the syscall
  frame check (`IsCurrentUserFrame`) and `RestoreContextToInterrupt` all
  see the CPU they expect.
- **At a switch it is freed only from user mode.** Saved from a user
  frame, all its state is in its TCB (registers, x87 by `FNSAVE`) and its
  directory, so any CPU may resume it: that CPU loads its CR3, puts its
  entry stack in its own TSS (`SetEntryThread`) and its x87 state
  (`FRSTOR`). Saved from a kernel frame (inside a syscall, on its entry
  stack, where kernel code may hold this CPU's data) it stays pinned to
  that CPU until its next switch from user mode. A KASSERT in
  `NoteRunLocked` checks that a migratable thread is never resumed inside
  a syscall on another CPU.
- In practice a Ring 3 thread leaves its CPU at user boundaries: syscalls
  run with interrupts off, and the ones that switch (`YIELD`,
  `SLEEP_TICKS`, exit) do it from the syscall's user frame. A preempted
  thread is then placed like any free thread (#323): it moves only to a
  strictly less loaded CPU, and a woken one by #322's rule.
- TLB: a CPU flushes user entries when it loads another CR3, and the lazy
  generation (`SyncTlb`) covers kernel changes, as for pinned programs.
- Time: `UPTIME` reads the TSC of the CPU it runs on, so a program that
  moves sees a monotonic clock only if the CPUs' TSCs agree. They do on
  QEMU and on CPUs with an invariant TSC; programs pinned off CPU 0
  already assumed it. The scheduler's ticks (`SLEEP_TICKS`, `cpuload`'s
  deadline) are global.
- Excluded: explicit affinities (`SetTaskAffinity` still refuses to change
  a Ring 3 thread's CPU).

#### CPU 0 services: the syscall moves first

The file system, the terminals, the window manager, audio and the network
are CPU 0 services (`kernel/docs/smp-affinity.md`). A migratable program
still uses them: `RunsOnAnyCpu` (`user_syscall.cpp`) lists the syscalls
that are safe on any CPU, and any other syscall made on another CPU is not
run there:

1. Nothing is done yet, so the user frame is exactly what the program
   left. `DispatchUserSyscall` checks that the two bytes before `eip` are
   `int 0x83` and moves `eip` back onto them.
2. `OnUserCpu0Syscall` sets `Thread::wants_cpu0` and switches to another
   thread (on a CPU other than 0 there is always at least its idle
   thread). `SwitchTo` saves a user context and, because of the flag, pins
   the thread to CPU 0 instead of freeing it. `FinishSwitch` wakes CPU 0
   and counts an `affinity_moves`.
3. On CPU 0 the thread executes `int 0x83` again with the same registers,
   and the syscall runs from the start. `NoteRunLocked` clears the flag.
   The thread is now an ordinary migratable thread on CPU 0. Its next
   switch from user mode frees it, and #323's rule moves it to a less
   loaded CPU.

So a program computes on any CPU and goes back to CPU 0 for each CPU 0
service, at the cost of one switch for each such syscall made elsewhere.
The syscalls safe on any CPU are:

- the ABI query, `YIELD`, `SLEEP_TICKS`, `EXIT`, `UPTIME` and
  `CPU_LOAD_STEP`;
- `CONSOLE_WRITE`, which writes to the scheduler's capture under its lock;
- `SCHED_STATS`, `PROCESS_INFO`, `SELF_IDENTITY` and `PROCESS_LIST`, which
  read under the scheduler's lock;
- the browser channel's IPC.

A thread pinned off CPU 0 by its creator (`smpbench` workers, `runuser`
probes) is not moved: as before, it gets the service's own answer there.

Every `/bin` program and `kcc-user` starts with `kMigrate`
(`run_isolated_program`), and so do the `cpuload` workers and the browser's
renderer.

Measured with `tools/smp_cube3d_spread.py` (2026-12-28, QEMU TCG, desktop):
two `cube3d 320 240 --software --bench 20` at once, each in its own
terminal tab.

| | CPU 0 | CPU 1 | Render per frame | fps |
|---|---|---|---|---|
| 4 vCPU, before | 100 % | 0 % | 53 / 29 ms | 10 / 17 |
| 4 vCPU, after | 100 % | 3 % | 4 / 4 ms | 13 / 16 |
| 1 vCPU | 100 % | — | 45 / 28 ms | 11 / 18 |

The drawing leaves CPU 0: render time per frame falls by a factor of 7 to
13. The frame rate barely moves, because the rest of each frame is
`GFX_PRESENT` and the desktop's composition in `kernel-main`
(`PRIORITY_CRITICAL`), and both stay on CPU 0, which is still saturated. A
cube's own drawing at 320×240 is small. The next gain is the desktop's
composition, not the program.

#### The probe

`-DKOS_RING3_MIGRATE_TEST=ON` builds `tools/tests/ring3_migrate_probe.hpp`
(and the program `ring3_migrate_probe.S`) into the boot; `make
ring3-migrate-test` (`tools/ring3_paging_test.py ISO --migrate`) boots it
with 1 and 4 vCPUs. Three rounds of 3 × CPUs migratable processes at
once, each with its own cookie at the same user address. Every one of 24
rounds a process loads the general registers and two x87 registers from
its cookie, spins in user mode long enough to be preempted and moved with
them live, then checks them, its own page and its own stack, writes its
own printable tag to its output (a `uaccess` copy on whatever CPU it is
on) and sleeps a tick. The second round kills a third of them while they
run. The kernel checks every exit code, the exact output (24 copies of the
tag), that the processes moved (migrations at least one per process, one
process on at least 3 CPUs), and that frames, heap and address spaces come
back after each round.

2026-12-28, QEMU TCG, four runs with 4 vCPUs: each time 32 processes
finished and 4 were killed, 89–144 migrations, processes on all 4 CPUs,
no state lost; with 1 vCPU no migration.

### Per-CPU view in top, ps and threads

#325. The views reuse the diagnostic counters instead of adding new
scheduler work:

- **CPUs** come from `SCHED_STATS` (no task IDs or names: any user may read
  it). `top` shows one entry per CPU the firmware listed, by slot. Before
  #325 the panel took the first `online_cpus` entries of `KOS_TOP_PANEL`,
  so a CPU that failed to start shifted the others and never showed as
  offline. Busy share is `busy_ticks` over busy + idle between two
  readings; `Ready`/`READY` is `ready_eligible` over `ready_samples`, the
  mean number of ready threads the CPU may run, sampled at every tick. The
  ready queues are shared, so a free thread counts for every CPU that may
  take it: compare the CPUs with each other rather than adding them up.
  A CPU offline at either reading has no rates (`off`, `--`). The helpers
  are in `kernel/user/cpu_view.h`, and the host test
  `tools/tests/process_list_format_test.c` checks them.
- **Rows** stay owner-only (`PROCESS_LIST`: own UID, own Ring 3 processes,
  even for root). The two bytes that were `reserved` (0) now hold
  `affinity` (`KOS_USER_AFFINITY_ANY` or the one allowed CPU) and `flags`
  (`KOS_USER_ROW_MIGRATE`; `KOS_USER_ROW_NEW`, set before the first run,
  when `cpu` means nothing). A migratable thread is pinned while it runs
  (#324), so it is reported as `ANY` + `MIGRATE`, never as that CPU. The
  snapshot size is unchanged. Clients reject unknown flags and CPUs past
  16.

The check is in `ring3-cpuload-test` (text mode, 1 and 4 vCPUs). With one
worker per CPU, `threads` lists every worker as `mig`. In the second
sample of `top -n 2 -d 10`, every CPU is listed, none is offline, and each
CPU's busy share is within 25 points of the `cpustat` trace taken just
before. The trace reads the same counters, so the two have to agree.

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
| `include/process/cpu0.hpp` | `Cpu0Scope` and `OnCpu0`: running a kernel service on CPU 0 |
| `arch/x86/hardware/interrupts/interruptstubs.s` | Re-entrant stubs, vectors `0x40` (local-APIC timer) and `0x41` (wake-up IPI), CR3 and frame hand-over on a switch |
| `src/process/timer.cpp` | `CpuTimerHandler` (AP tick) |
| `src/lib/syscall_table_init.cpp` | `kos_cpu_*`, `kos_thread_*`, ending a program's workers |
| `application/smpbench.c` | Parallel prime counting benchmark |
| `include/kos/sched_stats.h`, `sched_stats_format.h` | Scheduler counters per CPU (#320) and their `cpustat sched` lines |
| `tools/smp_baseline.py` | The measurement above, at 1, 2 and 4 vCPUs |
| `tools/smp_matrix.py`, `smp_matrix_reference.json` | The regression matrix (#326) and its reference |
| `tools/tests/smp_balance_probe.hpp`, `tools/smp_balance_test.py` | The kernel-thread probe and its per-run checks |
| `tools/smp_cube3d_spread.py` | Two software `cube3d` on the desktop: where the drawing runs |
