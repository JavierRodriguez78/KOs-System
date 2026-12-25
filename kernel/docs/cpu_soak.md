# The learning under long real use (#480)

The last step of the series #473: KOs learning the background CPU quota from
its own use, with nothing made up. The [experiences](cpu_experience.md) (#474),
the [learning signal](cpu_learning_signal.md) (#475), the
[training inside KOs](cpu_learn.md) (#476), the [learned weights on
disk](cpu_weights.md) (#477), the [shadow evaluation](cpu_shadow.md) (#478) and
the [NeuralNet tile](cpu_adaptive.md#on-the-desktop) (#479), all running
together for hours, through power cuts and reboots.

**Result: the learning works and survives everything it was put through, but
the learned model never beat the rule by the margin. The rule kept the quota
all along, as the series asks when the model does not win.** The long run
also found a bug: the experience store dropped 11% of its records under
heavy load. It is fixed here ([below](#records-dropped-under-load)).

## Procedure

[`tools/cpu_soak.py`](../../tools/cpu_soak.py)
(`cmake --build build --target cpu-soak`, four hours) boots KOs in QEMU again
and again on **one disk that is kept**, starting from the seed image: learning
(the default), with no experiences, no weights and no state but what these
boots make.

Each boot logs in, starts `cpustat record` and moves the mouse 10 times a
second all along. Until its time is up it does activities picked at random
from a fixed seed (`--rng`, 480):

| Activity | Share | What |
|---|---|---|
| a program | 55% | `cube3d 320 240 --software` (two thirds) or `128 96`, for 90 to 240 s (`--bench`: it quits by itself), in front of 0, 1, 2 or 4 background threads (`cpuload`) |
| a load alone | 20% | 1, 2 or 4 background threads, 90 to 240 s |
| a rest | 25% | nothing for 60 to 180 s: the trainer runs only when the computer is idle |

Between activities `cpuadapt` is read in the terminal, and the whole status
line is kept (`polls.jsonl`). Each boot ends:

- with a **power cut** (QEMU killed): during a training run if one starts
  within two minutes (`cut-training`), else wherever it is (`cut`);
- every third boot, with `shutdown --confirm`, which powers off at once too.

Between boots the disk is read on the host: the experiences
([cpu_experience.py](../../tools/cpu_experience.py)), the weights
([cpu_weights.py](../../tools/cpu_weights.py)) and the bytes in
`/var/lib/cpuadapt`. The tool checks:

- the records: new ones in each boot, every number once, at most one damaged
  record per cut;
- the disk: never over the store's 2 MiB and the three weight files;
- the weights: never a `learned.tmp` left over, `learned.mdl` always valid, and
  **at each boot the very weights saved before the cut** (version and CRC);
- each boot's last status: the store `ok`, the trainer within 3 s of CPU a
  minute, no record dropped;
- with `--compare MINUTES`, the desktop on copies of the final disk with the
  same work (cube3d 320×240 in front of 2 background threads, the mouse
  moving): with the rule alone (`cpuadapt active rule`) and learning. Learning,
  the input latency's p95 may be at most 1.5 times the rule's plus 5 ms (as
  #476), and the frame time at most 15% longer.

A run stopped halfway goes on with the same output folder.

## Results

2026-12-25, 2 vCPUs under TCG, 512 MiB, on a WSL host doing other work too.
**6 hours** (`--hours 6 --boot-minutes 45 --compare 5`), before the fix
below: 8 boots, 362 minutes.

### Boots

| Boot | End | Min | Records kept | Bytes | Weights at boot | Saved | Dropped |
|---|---|---|---|---|---|---|---|
| 0 | cut during training | 47 | 2,112 | 135,684 | test | v1 | 635 |
| 1 | cut | 48 | 4,576 | 293,896 | v1 `ffa775e5` | v2 | 257 |
| 2 | shutdown | 46 | 7,072 | 453,640 | v2 `88c9deb5` | – | 205 |
| 3 | cut | 47 | 9,568 | 613,384 | v2 `88c9deb5` | v3 | 300 |
| 4 | cut | 50 | 12,096 | 775,176 | v3 `680be8a0` | v4–v6 | 425 |
| 5 | shutdown | 46 | 14,400 | 922,632 | v6 `02f3ea2e` | v7, v8 | 402 |
| 6 | cut | 48 | 17,088 | 1,094,664 | v8 `2b824ee3` | v9–v11 | 164 |
| 7 | cut | 31 | 18,816 | 1,205,256 | v11 `37c94212` | v12, v13 | 45 |

- **Experiences:** 18,816 records in 8 boots, numbered 1 to 18,816 without a
  gap or a repeat, and none damaged, after 6 power cuts and 2 shutdowns.
  1.2 MB on disk, within the store's 2 MiB. The ring had not wrapped yet: the
  store holds about 9 hours.
- **Weights:** every boot loaded exactly the newest weights saved before the
  cut, with the same CRC, including after the cut in the middle of a training
  run (boot 0). Never a `learned.tmp` left over, never a damaged file.
- **Training:** 13 runs, 13 versions. Accuracy on its own rows from 77.9%
  (928 rows, boot 0) to 97–99% (2,048 rows). The labels are mostly "keep":
  80–96% of the rows (for example `0/0/1932/17/99` in boot 6, for
  −10/−5/keep/+5/+10).

### Shadow evaluation

42 verdicts were seen among the status lines read (one evaluation every 5
minutes, the status read every 2 to 4): **9 wins, 23 ties, 10 losses**. The
best streak seen was **2 wins out of the 3 needed**, twice (v2 in boot 2, v7
in boot 5), each ended by a tie or a loss. **`takes=0` in every boot: the model
never had the quota.**

Why it does not win:

- **The rule is right most of the time.** With most labels "keep" and the rule
  proposing "keep", many evaluations score both at 0 errors (`rule_err=0
  model_err=0`, a tie). A model cannot be 0.1 step better than a rule with no
  error.
- **When the model is better, often not by enough.** For example `rule 59,
  model 6` is a tie: the margin is 100 thousandths of a step, decided before
  measuring.
- **When it is worse, it is much worse.** For example `rule 729, model 1875`
  (v7, a load alone with 4 threads): the model learned the frequent cases and
  misses the rare ones.

The records keep both sides' proposals as they were made, and, labelled
afterwards with the learning signal, give the same picture for every boot
with learned weights (boots 2 to 8, 16,299 labelled records): **rule 225,
model 258** thousandths of a step. The model was better in 4 boots out of 7
(boot 3: 264 vs 350; boot 7: 63 vs 107) and worse in the other 3 (boot 6: 478
vs 250).

### Costs

| | Budget | Measured |
|---|---|---|
| store on disk | 2 MiB + 3 × 516 B | 1.2 MB after 6 hours |
| trainer's CPU in any minute | 3 s | 2,989 ms at most (boot 6) |
| a training batch | – | 19 ms at most |
| the service's step | 2 ms | mean 48–86 µs; 6 of 20,803 steps over budget, dropped as designed (one of 100 ms, boot 3) |
| kernel heap | fixed | `heap_kib=4469` in every boot |
| free RAM | – | 113,700 KiB at the start of each boot, 112,988–113,092 at the end: no growth across boots |

### The desktop: the rule alone against learning

On copies of the final disk (weights v13), the same 5 minutes:

| | Rule alone | Learning |
|---|---|---|
| input latency p95, median of the samples | 80.2 ms | 85.6 ms |
| cube3d's frame time, median | 185.3 ms | 188.5 ms |
| mean quota | 37.7% | 32.0% |
| background work units, mean a second | 5,104 | 4,122 |

The desktop does not get worse within the thresholds (+7% latency, +2% frame
time, both near QEMU's noise). Learning, the rule's tries lowered the quota
further, and the background did 19% less work for no better frame time. That
is why the tries' outcomes are labelled and learned from, and why the rule,
not the model, decides.

### Records dropped under load

`store_dropped` was 45 to 635 in every boot: **2,433 records, 11% of those
made**, never with a failed write (`store_errors=0`). The losses came during
the activities with 4 background threads, also in stretches whose slowest
write took 3 s. A queue of 64 records (64 s) cannot fill up in 3 s of writing:
the writer was not running at all.

It ran at `PRIORITY_LOW`. With the desktop, the program and a background load
at a high quota keeping both CPUs busy at normal priority, the scheduler gave
it no time for over a minute, and the records waiting in memory were dropped.
These are the records of the busiest moments, the ones with the most to teach
the model.

**The fix:** the writer runs at normal priority. It sleeps between batches,
and writes 2 KiB about every 32 s. The same test before and after, on a fresh
disk (cube3d 128×96 in front of 4 background threads, twice 4 minutes):

| Writer | Dropped | Slowest write | Frame time, at a quota of 90–99% |
|---|---|---|---|
| low priority | 135 | 5.8 s | 124 ms |
| normal priority | 0 | 1.3 s | 123 ms |

The desktop does not notice. The frame time depends on the quota the rule
picks (48 ms at 36%, about 124 ms at 90–99%), so the runs are compared at the
same quota. The trainer stays at low priority: it is meant to run only when
the computer is idle.

The 6-hour run above was made before this fix, so its records lean even more
towards quiet moments than KOs's use does.

### Not done

- **A real PC.** Only QEMU under TCG was measured. The checks hold anywhere;
  the times are QEMU's.
- **A longer run.** The ring of segments did not wrap in 6 hours (about 9 are
  needed). Wrapping is covered by the host tests (`test_cpu_learn.cpp`,
  `test_cpu_experience.cpp`).

## What the series leaves

KOs learns from its own use, keeps what it learns across cuts and reboots,
stays within every budget, and shows it all in the NeuralNet tile. The
learned model, a 6-8-5 network fed by counters and the outcomes of the rule's
own tries, **does not beat the rule**: the rule keeps the quota, and the
shadow evaluation will hand it over by itself if a later model does better.

What could change that, and would be new work:

- **Better data:** more tries in more varied loads, so that the labels are not
  mostly "keep". With the fix above, the busiest moments are now kept.
- **Another target:** the model is trained to copy the label, and judged
  against the rule on the same label. Rare, costly mistakes weigh as much as
  frequent harmless ones.
- **Other inputs:** the six inputs (CPU use, ready tasks per CPU, frame time,
  free RAM, background use and the quota) cannot tell apart some loads that
  need different quotas.
