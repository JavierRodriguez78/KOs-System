# Thread affinity: where every thread may run (#321)

Part of #319 (spread threads over the CPUs). [#320](smp.md#measuring-how-work-spreads)
measured that CPUs 1 and up stay idle while work waits for CPU 0. This
page lists every place that creates a thread, the affinity it gets and the
reason, and sorts the threads into those that must stay on CPU 0 and the
candidates for placement (#322) and for Ring 3 migration (#324). It changes
no permission and no placement.

## The model

`process/affinity.hpp`. Every creation path states the affinity; there is
no default any more, so a new path cannot inherit CPU 0 by omission.

| Kind | Value | Meaning |
| --- | --- | --- |
| Explicit | a CPU index | Chosen by the caller for a stated reason (a CPU's idle thread, one worker per CPU, a measurement). Kept as given: placement never moves it |
| Automatic | `affinity::kAny` (-1) | Any online CPU; the scheduler places it |
| CPU 0 service | `affinity::kCpu0` (0) | A thread of a single-CPU subsystem (below) |
| Inherited | from the creator's request | A legacy program's workers (`kos_thread_create`) take the CPU the program asks for, or any. A kernel thread that needs a CPU 0 service for a moment takes `Cpu0Scope` (`cpu0.hpp`) and keeps its own affinity otherwise |

Ring 3 threads are always pinned to one CPU: `uaccess` copies rely on it
(#107). For them "automatic" can only mean choosing that one CPU when the
program starts.

### Why CPU 0

- The PIC delivers every legacy interrupt (timer, keyboard, mouse, disk,
  NIC) to CPU 0. Only the local-APIC timer and the wake-up IPI reach the
  others.
- The terminals (`TTY`), FAT32 and ATA, the window manager and the
  network stack (lwIP, e1000) protect their data by disabling interrupts,
  which does not stop another CPU. FAT32 holds no lock at all, and the
  protected file calls refuse to run elsewhere (`user_file_io.cpp`:
  "Current ATA/FAT services are CPU0-only").
- What is already safe on any CPU: the scheduler (its spinlock), the heap,
  PMM and paging (their spinlocks), the graphics API (its spinlock), the
  browser's renderer channel (`web_render_channel.cpp`), CPU telemetry and
  the experience store's queue.

## Creation paths

| Path | Callers | Affinity | Reason |
| --- | --- | --- | --- |
| `Scheduler::CreateTask` | all of the below | stated by the caller | — |
| `ThreadManager::CreateSystemThread` | keyboard, `service-manager`, `networkd`, `tcp-ipv4`, `audiod`, `audiotest`, extra `shell`s, `initd` units and supervisor, `desktop-browser` / `desktop-player` launchers, `ide-build` | `kCpu0` | Drivers, terminals, file system, network, window manager |
| `ThreadManager::CreateUserThread` | shell command threads | `kCpu0` | Terminal and file system |
| `ThreadManager::SpawnProcess` | `init`, desktop apps (`window_manager.cpp`) | `kCpu0` | Loads the ELF from FAT32; the legacy loader then frees the program's own code (below) |
| `SchedulerAPI::CreateThread` | none today | `kCpu0` | Kernel code of unknown needs |
| `ThreadManager::CreateWorkerThread` | `kos_thread_create` (legacy programs) | inherited: the CPU asked for, or `kAny` | Workers compute; kernel services they call go through `OnCpu0` |
| Legacy ELF loader (`elfloader.cpp`) | legacy programs | `kAny` while the program's code runs, back to `kCpu0` after | Its kernel calls are wrapped in `OnCpu0` (`sysapi.cpp`) |
| `Scheduler::StartReaper` | boot | `kCpu0` | Frees stacks and address spaces, and calls the window manager, audio and network teardown: stays (checked in #322) |
| CPU telemetry sampler | boot | `kCpu0` | Deliberate: high priority on CPU 0, so a load elsewhere cannot starve the measurement of itself |
| `cpu-adaptive`, `cpu-experience`, `cpu-learn`, `cpuquota-sweep`, `cpu-model-load`, `gpu-model-check`, `gpucompute` | boot, commands | `kAny` | Computation; the file accesses take `Cpu0Scope` (fixed here, below) |
| AP idle threads (`smp.cpp`) | `StartAps` | explicit: their CPU | One per CPU by definition |
| `UserElf::Start` / `CreateUserTask` (Ring 3) | see the next table | explicit, always stated | One CPU per Ring 3 program (#107) |

### Ring 3 programs

| Started by | CPU | Reason |
| --- | --- | --- |
| Every `/bin` program (`run_isolated_program`), `kcc-user`, the browser | `kMigrate` | Computes on any CPU. A syscall only CPU 0 serves (files, terminals, windows, audio, network) made elsewhere is rewound and the thread moves to CPU 0 first: [smp.md](smp.md#cpu-0-services-the-syscall-moves-first) |
| The browser's renderer (`web_render_channel.cpp`) | `kMigrate` (#324): placed at start, then free to move; `kPlaceAtStart` in #322 | Its only syscalls are its channel's IPC, sleep and uptime, all safe on any CPU |
| The renderer's lab variant (`KOS_WEB_RENDERER_LAB`) | `kCpu0` | A test build; kept as it was measured |
| `cpuload` workers | `kMigrate` (#324): placed at start, then free to move at user-mode boundaries; `kPlaceAtStart` in #322; worker *i* on CPU *i* mod *n* before | Its only syscalls are the load step, sleep and exit |
| `smpbench` workers | explicit: worker *i* on CPU *i* | One per CPU |
| `runuser` probes | explicit: CPU 0 or the last CPU | Tests of #107 on a CPU other than 0 |
| ABI boot probes (context, fault, uaccess, syscall, ELF32) | `kCpu0` | Preserve their original pinned placement, PIT and interrupt assumptions; no console grant |

## Threads observed

`cpustat sched`'s census, with each thread's name dumped once from a local
build (2 vCPUs, 2026-12-27):

| Thread | Affinity | Text mode | Desktop | Verdict |
| --- | --- | --- | --- | --- |
| `kernel-main` (boot thread; the desktop's main loop, `PRIORITY_CRITICAL`) | 0 | yes | yes | Stays: the window manager and services |
| `keyboard-thread` | 0 | yes | yes | Stays: keyboard IRQ and the terminal |
| `shell` (one per terminal) | 0 | — | 2 | Stays: terminal and file system |
| `networkd`, `tcp-ipv4` | 0 | yes | yes | Stay: e1000 IRQ, lwIP |
| `process-reaper` | 0 | yes | yes | Stays: its teardown calls the window manager, audio and the network stack (checked in #322) |
| `cpu-telemetry` | 0 | yes | yes | Stays, deliberately |
| `cpu-adaptive`, `cpu-experience`, `cpu-learn` | any | yes | yes | Free already; were seen on CPU 1 |
| `idle-thread`, `idle-cpuN` | own CPU | yes | yes | By definition |
| `cpustat` (the Ring 3 program reading) | 0 | yes | yes | Every `/bin` program: needs #324 |

The census counts a thread as a program's when it has its own address
space; `kernel-main` has one in text mode, so it counts there as a pinned
program thread.

## Found and fixed

**Free threads used FAT32 from any CPU.** `cpu-experience`, `cpu-learn`
(through the experience store's `KernelFiles`) and `cpu-model-load` run
with `kAny` and called FAT32 directly: reads, appends, renames and
removals of `/var/lib/cpuadapt`, and the model file. They were seen on
CPU 1. FAT32 holds no lock, so a write there at the same time as the
shell or a program on CPU 0 could corrupt the file system. Each of those
calls now takes `Cpu0Scope`: the thread moves to CPU 0 for the call and is
free again afterwards. Their computation stays on any CPU.

## Open

- **`Logger::Log` from free threads.** It writes to the terminal and
  reads the RTC, both CPU 0 services, and the free threads above log from
  any CPU. Wrapping it in the header is not safe: it is called from
  interrupts and under spinlocks. To be routed through CPU 0 or a queue in
  a later issue.

## Candidates

| Group | Threads | What it needs |
| --- | --- | --- |
| Placed since #322 | the browser's renderer and `cpuload` workers (at start); new and woken `kAny` kernel threads | Done: [placement](smp.md#placement), with an IPI to the chosen CPU |
| Checked in #322, stays | `process-reaper` | Its teardown calls CPU 0 services: the window manager (`appgfx::ProcessExit`), audio, ping, DNS and TCP mailboxes |
| Ring 3 migration validated (#324), opt-in (`affinity::kMigrate`) | the `cpuload` workers, the browser's renderer | Their syscalls are safe on any CPU ([Ring 3 migration](smp.md#ring-3-migration)) |
| Still on CPU 0 after #324 | every `/bin` program, `kcc-user`, the browser | Not a migration matter: a way for a Ring 3 thread elsewhere to reach CPU 0 services (file I/O, network, terminals), or those services made safe on any CPU |
| Stay on CPU 0 | `kernel-main`, keyboard, shells, `networkd`, `tcp-ipv4`, `audiod`, `service-manager`, `initd`, `cpu-telemetry` | Their subsystems made safe for parallel use first |

## Checked

- Explicit affinities unchanged: `ring3-smpbench-test`,
  `ring3-runuser-test` (probes on the last CPU) and `ring3-smp-test`
  (#107: CR3, TLB and lifecycle on several CPUs).
- Migratable workers: `ring3_cpuload_test.py` checks worker count and
  actual background execution on every CPU over a bounded telemetry
  window, not a fixed placement in one process listing.
- No placement changed: `smp_baseline.py` gives the same census.
