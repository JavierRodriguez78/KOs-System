# The adaptive CPU service (#82)

The fourth piece of the adaptive CPU work (#77). A kernel thread takes each
telemetry sample ([cpu_telemetry.md](cpu_telemetry.md), #80) and works out
what two choosers would do with the background CPU quota
([cpu_quota.md](cpu_quota.md), #78): a fixed rule, and the model
([cpu_model.md](cpu_model.md), #79).

**By default it learns** (#475): the rule is in charge of the quota through
the [active mode](#the-active-mode), and now and then tries a change of its own
of 5 points, so that the model can learn from what follows
([cpu_learning_signal.md](cpu_learning_signal.md#exploration)). The model never
acts while learning: it only proposes, and is recorded. `cpuadapt observe`, or
`cpuadapt.mode=observe` in `/etc/services.cfg`, leaves it only observing:
recording the proposals and changing nothing.

## Turning it on and off

It starts with KOs, with the test weights loaded until there are trained ones
(#81), and learns.

- Not at boot: `service.cpuadapt=off` in `/etc/services.cfg`. Started by hand
  after that, it has no model until `cpuadapt model test`.
- What it does at boot: `cpuadapt.mode=learn` (the default), `observe` or
  `rule` (the rule in charge, with no tries) in `/etc/services.cfg`.
- In a desktop terminal: `cpuadapt on` and `cpuadapt off`.

| Command | |
|---|---|
| `cpuadapt` | its state and totals |
| `cpuadapt on`, `cpuadapt off` | start it, stop it |
| `cpuadapt learn` | the rule in charge, with tries of its own: the default at boot |
| `cpuadapt train`, `cpuadapt train stop` | a run of the [training inside KOs](cpu_learn.md) now, or its end |
| `cpuadapt model previous` | back to the previous [learned weights](cpu_weights.md) |
| `cpuadapt shadow` | a [shadow evaluation](cpu_shadow.md) now: the learned weights against the rule |
| `cpuadapt active rule` | puts the rule in charge of the quota, with no tries |
| `cpuadapt active model` | the quota to the learned weights, while learning; refused without them. Normally the [shadow evaluation](cpu_shadow.md) hands it over |
| `cpuadapt observe` | back to observing, with the quota at 100% at once |
| `cpuadapt log [N]` | the last N records (8 by default, 64 at most) |
| `cpuadapt model none\|test\|bad` | for testing: no model, the test weights, or invalid weights |
| `cpuadapt model file PATH` | a [model file](cpu_model_file.md), run on the [GPU or the CPU](#gpu-or-cpu) |
| `cpuadapt run auto\|cpu\|gpu` | where a model file runs: chosen, or forced for diagnosis |
| `cpuadapt fault gpu` | for testing: the next inference on the GPU loses the device midway |

The same lines go to the serial log, where the records start with
`cpuadapt-log: `.

## Its experiences on disk

Each step with a complete sample is also kept on disk, with what happened over
5 windows after the next one, for the learning inside KOs (#473). See
[cpu_experience.md](cpu_experience.md) (#474), and what the model learns from them [cpu_learning_signal.md](cpu_learning_signal.md) (#475); `cpuadapt` ends its status with
the store's (`store=…`).

## The thread

- It has its own thread, `cpu-adaptive`, at normal priority on any CPU. It
  does not use the Service Manager's `Tick()`, which the desktop's loop
  drives in graphics mode: a slow step there would delay the desktop.
- Every 250 ms it looks for a new sample, and takes one step per sample.
- **Time budget**: 2 ms per step. A step over it has its proposals dropped;
  after five in a row the service stops itself and says so in the log.
- **Memory budget**: 16 KiB, checked when KOs is compiled: the stack (8 KiB),
  the model and the trace, all of fixed size.
- **Stopping** never waits for the thread: it ends at its next wake-up.
  Nothing else in KOs waits for the service, and KOs boots and works the same
  without it.

## No signal, no recommendation

A sample is used only if it is whole and recent. Otherwise the step is
recorded and neither the rule nor the model proposes anything:

| `sample` | Cause |
|---|---|
| `none` | there is no sample yet |
| `stale` | older than 1.5 s, or the one already used (2 s without a new one) |
| `incomplete` | a partial window, or a signal is missing |

A missing or invalid model only silences the model: the rule goes on, and
`model_status` gives the reason (`no-model`, `bad-size`, `bad-version`,
`not-finite`, `bad-normalization`). There are no trained weights until #81.

## The rule

Thresholds on the frame time of the program in use (`frame_us`), with hysteresis:

| Situation | Proposal | `why` |
|---|---|---|
| 40 ms or more in 2 windows in a row | −5; −10 from 100 ms | `slow` |
| the same, but background work uses under 5% of the CPU | none: it is not the cause | `not-background` |
| the same, with the quota at its 20% floor | none | `floor` |
| 20 ms or less, or nothing drawing, in 5 windows in a row | +5 | `calm` |
| the same, at 100% | none | `normal` |
| between 20 and 40 ms, or not for long enough | none | `hold` |
| background work ran under a reduced quota and got nothing done | +5 | `progress` |
| in the 5 windows after a change or a proposal | none | `settling` |

- "In a row" means consecutive samples. An unusable or missed one starts the
  count again.
- The 5 windows after a change are the control's 5 s cooldown, so the rule
  never asks for something it would refuse.
- With no program drawing in the active window nobody is waiting, so it
  counts as calm.
- Until #81 the rule used the input latency p95, which the quota barely
  changes ([training](cpu_training.md)).
- `tools/cpu_model_train.py` chose the thresholds from the training scenarios
  ([results](cpu_training.md#results)).

## A record

```text
cpuadapt-log: seq=41 sample=ok age_ms=120 cpus=2 cpu_pct=100.0 ready=4 input=10 p95_us=32310 frames=13 frame_us=76200 ... quota=100.0 rule=-5 why=slow rule_outcome=observed model=- model_status=no-model model_version=0 trained=0 model_outcome=none cost_us=14
```

- The signals, in the units of `cpustat`, and `age_ms`, the sample's age.
- `rule` and `model`: the change proposed in percentage points; `-` is no
  recommendation, and `0` is to keep the quota.
- `model_version` and `trained`: which weights proposed it. Test weights have
  version 0 and `trained=0`.
- `rule_outcome` and `model_outcome`:
  - `none`: no change proposed;
  - `observed`: a change, only recorded;
  - `rejected`: a change with no room left (below 20% or above 100%);
  - `dropped`: the step went over its time budget;
  - `applied`: the active mode did it.
- `pilot`: what the active mode was doing; `off` while observing.
- `run`, `place`, `gpu_wait_us` and `gpu_busy_pct`: where a model file ran
  and why, how long its scores took on the GPU, and how busy KOs kept the
  GPU in the window before ([GPU or CPU](#gpu-or-cpu)). `run=none` and
  `place=-` with the built-in model.

The trace keeps the last 64 records and overwrites the oldest. Like the
samples, it holds counts and times only: never which key was pressed or what
was typed. `cpuadapt` adds the totals: steps, samples not used, what each
chooser proposed, how often both agreed, and the cost.

While only observing, the quota stays at 100%. The rule and the model therefore
see the same desktop every time, and go on proposing to lower it for as long
as it is slow. What would happen after a change is not in these records:
that is measured in #81 and #83.

## The active mode

With `cpuadapt active rule`, or while learning, a pilot
(`cpu_adaptive_pilot.cpp`) decides which proposals to act on. It lasts until
`cpuadapt observe`, `cpuadapt off` or a reboot (which learns again). While the
rule is in charge, the quota cannot be changed by hand (`cpuquota` answers
`refused`): `cpuadapt observe` first. Every change goes through the quota's control ([cpu_quota.md](cpu_quota.md)),
with its bounds, cooldown and lease: if the service dies, the quota goes back
to 100% by itself.

The limits were fixed before comparing anything:

| | Value |
|---|---|
| Between two changes | a measurement: 5 windows, without the one in which the quota changed |
| To keep a lower quota | the frame time at least 10% below the one at the last good quota |
| To show that gain | 6 changes down, or 3 measurements without another change |
| Without it | back to the last good quota, and no lowering for 30 windows, doubled each time up to 480 |
| After raising by choice | no lowering for 30 windows |

The gain is checked over several changes because one alone is lost in the
noise of the frame time.

It goes back to 100% at once, and measures again from there, when:

| `pilot` | Cause |
|---|---|
| `no-signal` | 3 windows without a sample or proposal, or 7 incomplete ones in a row; a few incomplete ones are only left out |
| `load-changed` | the program starts or stops drawing, or the ready tasks change by 2 on average, plus one per CPU under a reduced quota: background tasks held back by it count as ready |
| `no-progress` | background work runs and does nothing in 2 windows |
| `external` | the quota is not the one it set: it lapsed, or someone else changed it |
| `unconfirmed` | no gain, and the last good quota was 100% |

If background work does less than 25% of what it did at 100%, the pilot raises
the quota 5 points instead, and does not go below that again until the load
changes.

## The rule against the normal policy

Measured in KOs on 2026-12-20 (#83): QEMU 8.2, TCG, on an Intel Core
i7-9700F, with a program drawing in front of a fixed load.

```sh
python3 tools/cpu_adaptive_compare.py ISO SEED OUT_DIR --game ceniza.uelf --runs 2
```

Each run lasts 4 minutes and the figures are means over its second half; the
first is the way down. The second pass takes the policies in the opposite
order. The tool repeats a run when other work used the computer.

| Scenario | Frame time (ms), normal → rule: pass 1 | pass 2 | Background work kept |
|---|---|---|---|
| ceniza, 1 vCPU, 2 threads | 329 → 264 (−20%) | 343 → 214 (−38%) | 39%, 31% |
| ceniza, 2 vCPU, 2 threads | 273 → 228 (−17%) | 332 → 220 (−34%) | 35%, 35% |
| ceniza, 2 vCPU, 6 threads | 452 → 247 (−45%) | 543 → 255 (−53%) | 43%, 36% |
| ceniza, 4 vCPU, 8 threads | 493 → 242 (−51%) | 449 → 248 (−45%) | 42%, 33% |
| cube3d, 2 vCPU, 3 threads and 1 in the foreground | 175 → 103 (−42%) | 148 → 104 (−30%) | 39%, 36% |
| cube3d, 3 vCPU, 6 threads | 145 → 75 (−49%) | 148 → 69 (−53%) | 34%, 29% |
| ceniza, 2 vCPU, 6 threads, 30 s on and 30 s off | 312 → 311 | 321 → 307 (−5%) | 103%, 93% |
| ceniza, 2 vCPU, no load | 203 → 190 (−6%) | 192 → 194 (+2%) | - |

- Under a steady load the rule wins all 12 comparisons and leaves background
  work over the 25% agreed beforehand. How much it wins varies a lot between
  passes.
- Without a load it never touched the quota, so the last row is what the
  noise alone does.
- With bursts it neither helps nor harms: getting down to a useful quota takes
  longer than a burst lasts.
- It settles. In 4 minutes the quota of the 6-thread scenario still moved
  between 20% and 40%, so it was measured once more for 20 minutes: 8 changes
  down in the first one, then a single one, from 20% to 25%, in the other 19
  (`--only game-2-6 --policy rule --seconds 1200`).
- A step cost 45 to 62 µs on average, once a second, except in one run with
  193 µs: there one step took 41 ms, most likely with another thread on the
  CPU meanwhile, and was dropped for being over its budget. The service's
  memory is under 16 KiB.

The model is not in this comparison. It did not beat the rule on the recorded
samples ([training](cpu_training.md#results)), so KOs refuses to put it in
charge. Since #475 the rule is in charge by default, with tries, so that the
model can learn ([cpu_learning_signal.md](cpu_learning_signal.md)).

## GPU or CPU

With `cpuadapt model file PATH` the service runs a [model file](cpu_model_file.md)
of any size in place of its built-in 6-8-5 model (#278). It chooses for each
inference whether the [virtual GPU](gpu_compute.md#models-on-the-gpu) or the
CPU computes it. Nothing else changes: the model still only proposes, and
a model file never takes charge of the quota (`cpuadapt active model` is
refused: only learned weights take it, see [shadow evaluation](cpu_shadow.md)).

### Loading

A thread of its own, `cpu-model-load`, does the slow part, so that no step
waits for it:

1. It reads the file in parts and checks it, as `cpumodel file` does.
2. It times five inferences on the CPU and keeps the fastest.
3. If the [GPU's boot check](gpu_compute.md#the-boot-check) passed, it loads
   the weights there, compares the GPU's scores with the CPU's on three
   inputs, and times what an inference on the GPU costs the CPU.
4. A model too slow for the CPU then keeps no copy in RAM. A reload reads the
   file again.

Until then the model is `loading`, and the rule alone proposes.

### The choice

| | Value |
|---|---|
| Too slow for the CPU | one inference over 1 ms, half the step's budget: it never runs there |
| The GPU is worth it | it costs the CPU at least 2 times less than computing on the CPU |
| Busy | KOs spent 25% or more of the last window waiting for its other 3D commands |
| To the GPU | 5 free windows in a row |
| Off the GPU | 2 busy windows in a row |
| After a failure | the GPU is tried again after 30 windows, then 60, up to 480 |

All were set before measuring.

- **Auto** (the default): the GPU when it is ready, holds the model, gave the
  CPU's scores, is free and is worth it. Otherwise the CPU, if the model fits
  its budget. Otherwise nothing runs, and the rule decides.
- **Forced** (`cpuadapt run cpu|gpu`), for diagnosis: always that side. If it
  cannot run the model, nothing runs and `place` says why. It never switches
  silently to the other one.
- **On the GPU** an inference is sent without waiting (`TryWith3d`, 1 ms
  sleeps), with a deadline of 300 ms. The time spent waiting is not charged
  to the step's budget; the time in the calls is.
- **If the GPU gives no scores**, the CPU computes that same inference when it
  may. A late result, or the 3D lock not free, counts as busy. Any other
  failure is retried later. A lost device is never used again.

**"Free" means not used by KOs.** VirGL does not tell its guests how busy the
host's card is. KOs only knows how long it waited for its own 3D commands:
the desktop's and the programs' (`VirtioGpuDriver::BusyUs`). Another program
on the host, or another virtual machine, may be using the card, and that is
not seen. The model's own inferences are posted, and do not count.

`cpuadapt` shows where it runs and why, the memory used on each side and the
changes:

```text
... model_file=/big.mdl file_status=ok run=auto where=gpu place=gpu-free gpu=ready gpu_host=software cpu_ok=0
worth=1 params=68869 model_ram_kib=0 model_gpu_kib=281 cpu_infer_us=8757 gpu_cpu_us=332 gpu_wait_us=29691
gpu_busy_pct=0.5 on_cpu=0 on_gpu=12 not_run=5 changes=1 to_gpu=1 busy_windows=0 gpu_failures=0 gpu_retries=0
heap_kib=4536 gpu_resources=12 gpu_resource_kib=28 gpu_device_kib=283
```

- **`gpu_host`** says who draws for the device on the host: `software`
  (llvmpipe: "the GPU" is the host's CPU), `reported` (a renderer that names
  something else, such as a GPU: the guest cannot prove it), `unknown`, or `-`
  without a 3D device. "On the GPU" in this page means on the virtual device,
  whichever of these it is.
- **At the end of the line** (#280): the kernel heap in use, and the resources
  KOs has alive on the virtual GPU, with their copies in RAM and the memory
  they take on the device. A model loaded on the device adds 24 to 28 KiB of
  RAM there: its weights keep none, and the 256 KiB buffer that loads them is
  freed once they are loaded ([validation](gpu_validation.md)).

| `place` | Meaning |
|---|---|
| `gpu-free` | on the GPU |
| `small` | on the CPU: the GPU would cost it more than computing |
| `waiting` | the GPU is free, but not for 5 windows yet |
| `gpu-busy` | KOs keeps the GPU busy, or it was late |
| `gpu-no-device`, `gpu-no-room`, `gpu-wrong` | no 3D device or boot check; the weights do not fit; its scores were not the CPU's |
| `gpu-loading`, `gpu-failed`, `gpu-lost` | being loaded; failed, tried again later; the device stopped answering |
| `forced`, `cpu-too-slow` | `cpuadapt run cpu\|gpu`; forced to a CPU that would go over its budget |

The serial log has a line for each change, and for each inference the GPU
did not finish.

### Results

[`tools/gpu_cpu_choice_test.py`](../../tools/gpu_cpu_choice_test.py)
(`cmake --build build --target gpu-cpu-choice-test`) runs the scenarios in
QEMU with two files of random weights: 6-24-5 (293 parameters) and
6-256-256-5 (68,869). One run on 2026-12-21: QEMU 8.2, TCG with 2 vCPU, an
Intel Core i7-9700F and a GTX 1660 Ti through WSL's D3D12. Other virtual
machines and containers were running (`--busy`), so the times are rough.

| | No 3D device | llvmpipe | GTX 1660 Ti |
|---|---|---|---|
| 6-24-5: CPU, CPU cost on the GPU (µs) | 42, - | 38, 455 | 39, 1,180 |
| 6-24-5 runs | on the CPU (`gpu-no-device`) | on the CPU (`small`) | on the CPU (`small`) |
| 6-256-256-5 on the CPU (µs) | 8,751: too slow | 8,757: too slow | 8,350: too slow |
| 6-256-256-5 runs | not at all: the rule decides | on the GPU, 281 KiB there, none in RAM | the same |
| Its inference on the GPU: CPU, waiting (µs) | - | 332, 29,700 | 282, 29,700 |
| `run cpu`, `run gpu` | not run, not run | not run (`cpu-too-slow`), GPU | the same |
| cube3d drawing, 33 windows | - | KOs's 3D work 43% (median): off the GPU after 2 windows, back 4 after the end | 72%: off after 1, back 4 after |
| Device lost midway | - | no scores; not run, and never on the GPU again | the same |
| The 6-24-5 again after it | - | on the CPU (`gpu-lost`) | the same |

- **KOs boots and works the same without a GPU**: the service observes and
  the files run on the CPU when they fit.
- **No switching to and fro**: with cube3d, two changes (off the GPU and
  back). After the loss KOs went on, and a model file loaded again. (With the
  desktop on the device, `virtio-vga`, the desktop is then given back to the
  CPU, as after any loss.)
- In QEMU, the CPU emulated, an inference on the GPU costs the CPU 0.3 to
  1.2 ms in calls. A model is therefore only worth the GPU from about
  5,000 parameters (0.7 ms on the CPU), and from about 7,000 it is already
  too slow for the CPU. Between the two, the GPU is chosen only when the
  measurements at load say so: a 6-64-64-5 went to the GPU in one boot and
  stayed on the CPU in another.

### Limits

- **Only KOs's own GPU work is seen**, as above.
- **Random weights**: no trained model file exists yet (#279). These only
  show where the work runs.
- The desktop's *NEURAL NET* tile shows the built-in 6-8-5 model only.
- A model loaded while the GPU's boot check is still running waits up to
  10 s for it.

## On the desktop

The *NEURAL NET* tile shows the model's 6-8-5 network on the left, and the
learning on the right (#479).

### The network

The network is drawn with the values of the model's last real inference
(`cpumodel::Explain`):

- **Neurons**: brighter the larger their value, within their own layer. The
  output in green is the change the model proposes.
- **Connections**: blue adds to the next neuron, orange subtracts; the
  stronger, the more visible.
- **Pulses** run once per inference along the connections that count. An
  inference takes microseconds: its trip is slowed down to 0.8 s.

The dot in the header says whether the model infers:

| Dot | Meaning |
|---|---|
| green | an inference in the last 2.5 s |
| amber | on, but without a usable sample, or with no model (only the rule proposes) |
| grey | the service is off |

### The learning

The words in the header say who has the background quota:

| Header | Meaning |
|---|---|
| `OBSERVING` | nobody: the quota stays at 100% |
| `LEARNING` | the rule, with tries of its own ([learning signal](cpu_learning_signal.md)) |
| `RULE ONLY` | the rule, without tries (`cpuadapt active rule`) |
| `MODEL IN CHARGE` | the model, handed the quota by the [shadow evaluation](cpu_shadow.md) |
| `STOPPED` | the service is off |

The panel has seven lines. Before there is anything to show, each line says so
(`NONE YET`, `NOT YET`, `NO MODEL`) instead of showing zeros:

| Line | Example | What it shows |
|---|---|---|
| experiences | `EXP 1992 7%` | records kept on disk ([cpu_experience.md](cpu_experience.md)) and their share of the 2 MiB of room |
| training | `TRAINING 45%`, `TRAINED 1X` | a run in progress, or the runs done since boot ([cpu_learn.md](cpu_learn.md)); `NO DATA`, `FAILED` |
| weights | `WEIGHTS V3`, `WEIGHTS V2 PREV`, `WEIGHTS: TEST` | the version of the learned weights the service runs ([cpu_weights.md](cpu_weights.md)) |
| shadow | `SHADOW LOSS 0/3` | the last verdict and the wins in a row, out of those needed |
| scores | `ERR M0.11 R0.05` | the model's and the rule's mean error in that verdict, in steps of 5 points |
| proposals | `RULE 0   MODEL -5` | the last step's proposals; whoever has the quota in green |
| last change | `LAST -5 TRY 2M` | the last change made to the quota: by the rule, the model, or a try, and how long ago |

Each step draws only the tile, at most ten times a second, and none while a
window covers any part of it; it is then up to date once a second. The panel
is drawn again only when what it shows changes, at most once a second (the
proposals and the time since the last change), as the network already was.
With the panel, the desktop's input latency is no worse than with the tile
before it (`cpu-dock-test --baseline`). In QEMU
(TCG, 2 vCPU, desktop at rest, one run) the CPUs were 13% busy with the pulses
and 5% with the service on and no model. Screens narrower than 1064 pixels do
not have the tile.

## Tests

- **Host** (`telemetry_tests`): unusable samples of every kind, the rule's
  thresholds, hysteresis, floor and progress, a simulated desktop on which
  the rule settles without swinging, a missing model and invalid ones, models
  with no room for their change, the time budget, and the bounded trace.
- **Host** (`telemetry_tests`, #278): where a model file runs in each case,
  the hysteresis, the forced modes, failures, retries and a lost device, and
  the engine with a model run outside it.
- **QEMU** ([`tools/cpu_adaptive_test.py`](../../tools/cpu_adaptive_test.py),
  `cmake --build build --target cpu-adaptive-test`). It checks, under a
  background load with the mouse moving:
  - started at boot with a model by default, and off with
    `service.cpuadapt=off`;
  - every record's signals against the `cpustat` sample it came from;
  - the test model's proposals against the Python reference;
  - no proposal from a missing or invalid model;
  - 64 records at most, however many are asked for;
  - stopping and starting again;
  - the quota's control never used: off, 100%, no request accepted or refused;
  - the input latency with the service against without it.

QEMU 8.2, TCG, on an Intel Core i7-9700F, under `cpuload` with one thread per
CPU (latencies: medians of complete windows, one run each):

| | 1 vCPU | 2 vCPU | 4 vCPU |
|---|---|---|---|
| input p95 without the service (ms) | 38.4 | 79.4 | 48.6 |
| input p95 with it (ms) | 54.7 | 68.2 | 46.4 |
| mean cost of a step (µs) | 151 | 51 | 41 |
| longest step (µs) | 10,314 | 896 | 816 |
| steps over the 2 ms budget | 1 of 99 | 0 of 118 | 0 of 109 |

- The p95 of a few windows moves this much from run to run, in both
  directions: these figures do not show that the service costs latency, nor
  rule out a small cost with 1 vCPU.
- They always had the service second. Measured in alternating order on
  2026-12-20 with 2 vCPU ([`tools/cpu_adaptive_latency.py`](../../tools/cpu_adaptive_latency.py),
  two boots, 8 blocks of 8 windows for each state), the mean p95 was 54.7 ms
  without the service (37.5 to 71.4) and 47.2 ms with it (38.8 to 63.1). The
  difference is within the noise (p = 0.14 in a permutation test): no cost
  shows. `cpu-adaptive-test` now measures without, with, with and without.
- A step is timed with the clock, so it includes any time in which another
  thread took the CPU. That is the likely cause of the one long step with
  1 vCPU. Its proposals were dropped, as designed.
