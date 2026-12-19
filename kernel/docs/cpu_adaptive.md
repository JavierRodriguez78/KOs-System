# The adaptive CPU service (#82)

The fourth piece of the adaptive CPU work (#77). A kernel thread takes each
telemetry sample ([cpu_telemetry.md](cpu_telemetry.md), #80) and works out
what two choosers would do with the background CPU quota
([cpu_quota.md](cpu_quota.md), #78): a fixed rule, and the model
([cpu_model.md](cpu_model.md), #79).

**By default it only observes.** It records the proposals and changes nothing.
The [active mode](#the-active-mode) acts on them, only when asked to.

## Turning it on and off

It starts with KOs, with the test weights loaded until there are trained ones
(#81), and only observes.

- Not at boot: `service.cpuadapt=off` in `/etc/services.cfg`. Started by hand
  after that, it has no model until `cpuadapt model test`.
- In a desktop terminal: `cpuadapt on` and `cpuadapt off`.

| Command | |
|---|---|
| `cpuadapt` | its state and totals |
| `cpuadapt on`, `cpuadapt off` | start it, stop it |
| `cpuadapt active rule` | puts the rule in charge of the quota |
| `cpuadapt active model` | the same for the model; refused while it has no trained weights |
| `cpuadapt observe` | back to observing, with the quota at 100% at once |
| `cpuadapt log [N]` | the last N records (8 by default, 64 at most) |
| `cpuadapt model none\|test\|bad` | for testing: no model, the test weights, or invalid weights |

The same lines go to the serial log, where the records start with
`cpuadapt-log: `.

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

The trace keeps the last 64 records and overwrites the oldest. Like the
samples, it holds counts and times only: never which key was pressed or what
was typed. `cpuadapt` adds the totals: steps, samples not used, what each
chooser proposed, how often both agreed, and the cost.

While observing, the quota stays at 100%. The rule and the model therefore
see the same desktop every time, and go on proposing to lower it for as long
as it is slow. What would happen after a change is not in these records:
that is measured in #81 and #83.

## The active mode

With `cpuadapt active rule`, a pilot (`cpu_adaptive_pilot.cpp`) decides which
proposals to act on. It lasts until `cpuadapt observe`, `cpuadapt off` or a
reboot. Every change goes through the quota's control ([cpu_quota.md](cpu_quota.md)),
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

## On the desktop

The *NEURAL NET* tile shows the model's 6-8-5 network with the values of its
last real inference (`cpumodel::Explain`):

- **Neurons**: brighter the larger their value, within their own layer. The
  output in green is the change the model proposes.
- **Connections**: blue adds to the next neuron, orange subtracts; the
  stronger, the more visible.
- **Pulses** run once per inference along the connections that count. An
  inference takes microseconds: its trip is slowed down to 0.8 s.

| State | Meaning |
|---|---|
| `WORKING` | an inference in the last 2.5 s |
| `WAITING` | on and with a model, but without a usable sample |
| `NO MODEL` | the service is on and only the rule proposes |
| `STOPPED` | the service is off |

`TEST` says the weights are not trained.

Each step draws only the tile, at most ten times a second, and none while a
window covers any part of it; it is then up to date once a second. In QEMU
(TCG, 2 vCPU, desktop at rest, one run) the CPUs were 13% busy with the pulses
and 5% with the service on and no model. Screens narrower than 1064 pixels do
not have the tile.

## Tests

- **Host** (`telemetry_tests`): unusable samples of every kind, the rule's
  thresholds, hysteresis, floor and progress, a simulated desktop on which
  the rule settles without swinging, a missing model and invalid ones, models
  with no room for their change, the time budget, and the bounded trace.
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
  rule out a small cost with 1 vCPU. #83 must repeat the runs.
- A step is timed with the clock, so it includes any time in which another
  thread took the CPU. That is the likely cause of the one long step with
  1 vCPU. Its proposals were dropped, as designed.
