# CPU and desktop telemetry (#80)

First step of the adaptive CPU work (#77): measure before acting. Once a
second the kernel records how busy the CPUs are, how quickly the desktop
handles input, how much memory is free and how much background work got
done. The CPU model ([cpu_model.md](cpu_model.md), #79) and the adaptive
service (#82) will read these samples, and the background quota
([cpu_quota.md](cpu_quota.md), #78) is what they act on. Taking samples
changes nothing in how the scheduler behaves.

The samples hold counts and times only. They never record which key was
pressed, where the mouse was or what was typed.

## Reading it

In a desktop terminal:

```text
root@kos:/# cpustat 3
seq=54 window_us=999540 complete=1 cpus=2 ticks=201 cpu_pct=12.4 ready=3 input=5 p50_us=12299 p95_us=33275 max_us=33275 dropped=0 frames=0 frame_us=- ram_free_kib=116912 ram_total_kib=131072 bg_ticks=0 bg_pct=0.0 bg_units=0 quota=100.0 cost_us=22
...
root@kos:/# cpuload 2 15
cpuload: 2 background threads for 15 s
```

cpustat is now a verified Ring 3 ELF installed as /bin/cpustat.uelf.
cpustat [N] prints the last N samples (default 5, maximum 64) in either
console, with the aggregate followed by a row for each detected CPU.
Offline CPUs have no values; online CPUs whose window is not yet
measurable are marked sample=unavailable. The aggregate derives from the
same valid core deltas, and topology changes mark a window incomplete.
Normal foreground aggregate lines are also mirrored to the serial log
with the stable cpustat: prefix; core rows have cpustat-core: instead.

cpustat stream S is an interactive, bounded 1–3600 second stream:
the process sleeps in the scheduler between samples, prints new sequences
and can be cancelled with Ctrl+C without affecting another terminal.
cpustat record S is the explicit low-disturbance serial recorder used
by the CPU research tools (0 stops it; 1–3600 seconds). It replaces their
old asynchronous stream spelling. Only an authenticated root foreground
launch of the verified ELF can configure that passive logger; it never
changes CPU quotas or scheduling. The recorder retains the historical
cpustat-stream acknowledgment and aggregate serial format. For data sets
it avoids rendering the terminal and typing during the measurement.
Each second it also writes the scheduler's counters per CPU
(`cpustat-sched:` and `cpustat-sched-core:` lines, cumulative), which
tools/smp_baseline.py turns into windows (#320, [smp.md](smp.md#measuring-how-work-spreads)).

cpustat sched prints those counters once: what each CPU ran, its halted
time measured with the TSC, ready threads, wake-ups, IPIs and a census of
threads by affinity. SCHED_STATS (112, kos/sched_stats.h, 1456 bytes) is
read only and holds counts, never task IDs or names.

In the kernel, telemetry::Copy() still returns the bounded history for
the adaptive service. User CPU_SAMPLE (94, ABI 1, 440-byte schema 1)
returns the newest sample or one retained sequence, as a value copy.

## A sample

| Field | Unit | What it is |
|---|---|---|
| `seq` | | 1, 2, 3... A gap means samples were lost from the history, not that a window was skipped |
| `window_us` | µs | The real length of the window, from the TSC clock (`kos::net::stack::NowUs`, the one `UPTIME` gives programs) |
| `complete` | 0/1 | 1 when the window lasted 0.9-1.1 s, no CPU came or went, and the CPUs' ticks advanced at least 80% of what that time gives. The first sample after boot is always 0. An incomplete window is reported as it is, never stretched |
| `cpus` | | CPUs online |
| `ticks` | | Scheduler ticks counted in the window, summed over the CPUs (100 a second per CPU) |
| `cpu_pct` | % | Busy share of those ticks: a tick is busy when a CPU was not running its idle thread |
| `ready` | | Tasks waiting in the ready queues when the window closed; the idle threads are not counted |
| `input` | | Keyboard and mouse events the desktop handled in the window |
| `p50_us`, `p95_us`, `max_us` | µs | Input latency: from the moment the driver queued an event (in its interrupt) to the moment the desktop finished handling it, whatever it did with it. The percentiles are nearest-rank over up to 256 events per window; `max_us` covers all of them. `-` when there was no input |
| `dropped` | | Events whose latency was not kept (past 256 in a window) |
| `frames`, `frame_us` | µs | Frames the program in the active window showed, and the mean time between them (#81). With none finished in the window, `frame_us` is how long the next one is taking; `-` when nothing has drawn for 3 s. A program that draws only when something happens looks slow for up to 3 s after it stops |
| `ram_free_kib`, `ram_total_kib` | KiB | Frames free and managed by the physical frame allocator (`PMM`). Read only: a signal, nothing manages memory from it. With QEMU's `-m 512` it manages 128 MiB |
| `bg_ticks`, `bg_pct` | ticks, % | Ticks spent running background tasks, and their share of all ticks |
| `bg_units` | | Work units background tasks reported: how far they got, not only how long they ran |
| `quota` | % | The background CPU quota in force ([cpu_quota.md](cpu_quota.md)): 100.0 is the normal policy, no limit |
| `cost_us` | µs | The sampler's own time for this sample |

**Background tasks** are the ones a quota may limit. A task is one only if
the kernel marks it before it first runs (`Thread::background`). Priority
does not decide it: `PRIORITY_LOW` also runs system services such as
`networkd` and `service-manager`. For now only `cpuload` marks its threads.
Each CPU counts the scheduler ticks of background tasks in
`PerCpu::background_ticks`, in the same timer tick that counts busy and idle
time.

## How it works

- **Sampler.** The `cpu-telemetry` thread runs at high priority on CPU 0, so
  a background load cannot starve the measurement. It sleeps until the
  window's end, reads the cumulative counters, and builds the sample from
  the difference with the previous reading. Those differences are correct
  when a counter wraps. The arithmetic is in `cpu_telemetry_stats.cpp`, with
  no kernel calls, and `telemetry_tests` checks it on the build machine:
  percentiles, complete and incomplete windows, wrapping counters, dropped
  events.
- **Input latency.** `InputEventQueue::Enqueue` stamps each event when a
  driver queues it. `DispatchQueuedInputEvents`, in the desktop's loop,
  records the time when it is done with the event, on every path the event
  can take. The record is a short critical section with interrupts off,
  which the sampler empties once a second. Neither side waits for the
  other.
- **`cpuload THREADS SECONDS [BURST] [fg]`** launches verified Ring 3 workers
  from `/bin/cpuload.uelf`, each placed on an online CPU at normal priority
  and free to migrate at user-mode boundaries (#324), and returns to the
  shell. The kernel grants only the fixed workload role, not the ability to create arbitrary threads. At most 16 load workers
  globally; 1–3600 seconds, burst 0–600 seconds. Invalid arguments are rejected.
  The default is background (subject to `cpuquota`); `fg` means quota-exempt,
  not a blocking terminal command. Each repeats 20,000 integer steps and a
  background worker accounts one unit per chunk through the constrained syscall.
  BURST alternates equal work/rest periods. Each invocation has an independent
  monotonic deadline; `cpuload stop` cancels all loads owned by the signed-in UID.
  Process control can cancel an individual worker. Reaping frees its address
  space, stack and completion slot; the sampler expires suspended or starved
  workers at the next sample. A failed partial start is rolled back.

## Comparing two builds of KOs

QEMU without KVM runs a tight loop several times slower when it lies across
two 4 KiB pages, and where a loop lands depends on everything linked before
it. An unrelated change once put the desktop's rectangle fill across a page:
input p95 with 2 vCPU went from 57 to 236 ms under load. `cpuload`'s own loop
has also moved, which divided its work units by four.

The hot kernel loops that run once per pixel or per byte are
therefore marked `KOS_IN_ONE_PAGE`
([`common/hot.hpp`](../include/common/hot.hpp)), which keeps each function in
one page. If a new build is suddenly slower, look there first: the function
must still fit in the size it is aligned to (`nm -S`).

## Testing it in QEMU

`ring3-cpuload-test` validates the installed worker, argument bounds, UID scope,
second-tab progress, memory reclamation, cancellation and natural expiry on 1/4 vCPU.
It also requires actual background ticks on every online CPU over six distinct
telemetry windows, rather than one worker per core in a single process listing.

```sh
cmake --build build --target cpu-telemetry-test        # 2 vCPU; --cpus N for others
```

[`tools/cpu_telemetry_test.py`](../../tools/cpu_telemetry_test.py) boots the
ISO in protected mode on a throwaway copy of the seed disk and opens a
terminal. QMP moves the mouse ten times a second the whole time, so the
desktop always has input to handle. The script takes six samples at rest,
starts `cpuload` with one thread per CPU, and takes six more. It checks:

- the units: windows of 0.9-1.1 s, about 100 ticks per CPU per second, free
  memory no larger than the total, latencies ordered p50 ≤ p95 ≤ max, no
  latency without input;
- consecutive samples, and at most a third of the windows incomplete in
  each set (under TCG, on a busy host, the sampler sometimes wakes up
  ~100 ms late: that window and the next one are honestly marked
  incomplete);
- no background work at rest; during the load, CPU at 90% or more and a
  clear background share with work units;
- that the input reaches the desktop, that the quota reads 100% (the
  control is off by default), and that
  the sampler costs less than 2 ms.

Historical baseline before #421 (kernel load workers): QEMU 8.2, TCG, on an Intel Core i7-9700F (medians of complete windows):

| | 1 vCPU, rest | 1 vCPU, `cpuload 1` | 2 vCPU, rest | 2 vCPU, `cpuload 2` | 4 vCPU, rest | 4 vCPU, `cpuload 4` |
|---|---|---|---|---|---|---|
| CPU % | 49 | 100 | 27 | 100 | 11 | 100 |
| ready tasks | 3 | 4 | 3 | 4 | 3 | 4 |
| input events/s | 10 | 10 | 10 | 10 | 10 | 10 |
| input p50 (ms) | 18.3 | 17.6 | 22.6 | 20.4 | 18.6 | 20.8 |
| input p95 (ms) | 38.6 | 38.9 | 39.6 | 47.9 | 38.9 | 73.9 |
| background % | 0 | 47 | 0 | 71 | 0 | 82 |
| background units/s | 0 | 3,039 | 0 | 9,671 | 0 | 17,235 |
| sampler cost (µs) | 26 | 25 | 27 | 27 | 26 | 30 |

What the numbers show:

- **The desktop has a floor of 16-40 ms.** In graphical mode, input is
  handled by the kernel's main loop, which sleeps 16 ms between rounds
  (`ServiceManager::TickAll` in `kernel_main.cpp`). An event waits for the
  next round, and a round that redraws takes longer.
- **On one CPU, the desktop under TCG uses half of it at rest**, and a
  background load at the same priority gets the other half. The latency
  barely changes, because the desktop and the load share the CPU in equal
  slices.
- **The worst case grows with the load** (p95 from 39 to 74 ms with 4 CPUs).
  These are the windows a background quota ([cpu_quota.md](cpu_quota.md))
  could improve. Whether it does
  is for #83 to measure, against a fixed rule.
- **The sampler costs about 25 µs a second**: 0.003% of a CPU.
