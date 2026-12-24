# The learning signal (#475)

The second piece of the series that lets the CPU model learn inside KOs from
its real use (#473). The experiences on disk ([cpu_experience.md](cpu_experience.md),
#474) say what was measured after each step. This page says **what the model
learns from them**: which change of the background quota each step should
have proposed.

**Written before measuring.** Everything in [The signal](#the-signal) and
[Exploration](#exploration) was fixed, and committed, before the validation
below was run. The results only say how well it works; they do not tune it.

## The problem

The model of #81 learned from labels taken from sweeps: each scenario was run
at every quota from 100% to 20% and back, so its best quota was known. In real
use nobody sweeps the quota. What there is instead is what the policy in
charge did, and what happened afterwards.

**In shadow the model sees nothing of the changes nobody makes.** If the
quota stays at 100%, there is no outcome at 60% to learn from. Something has
to act for the model to learn, and to try, now and then, what it would not
otherwise see. That is [exploration](#exploration).

## The signal

The same objective as #81 ([cpu_training.md](cpu_training.md#the-target)),
with the same numbers, decided then:

- the program in use keeps its frame time **within 10%** of the best one
  (`FRAME_SLACK = 1.10`);
- background work keeps **at least 25%** of what it does without a limit
  (`MIN_PROGRESS = 0.25`);
- with no program drawing, the target is **100%**.

The difference is where the curves come from: not from a sweep, but from the
experiences, as they arrive.

1. **An observation** is an experience with its whole outcome (5 windows, not
   `partial`, [cpu_experience.md](cpu_experience.md)): at the quota of the
   outcome's end, the mean frame time and the background work per window.
   Outcomes whose quota changed within them are left out, as #81 left out the
   first window at each quota.
2. **A load** groups the observations of the same situation, as the pilot
   tells one load from another (#83): the same boot, the same CPUs, a program
   drawing or not, and ready tasks that do not move by more than
   `kReadyChange` (2) from the load's first measurement, plus one per CPU while
   the quota is below 100% (a lower quota turns background tasks that were
   running into ready ones). Anything else starts a new load.
3. **The curves** of a load are the mean frame time and the mean background
   work at each quota it has observations for, made monotonic (isotonic
   regression), exactly as #81's `Scenario` does.
4. **The target** of a load is #81's: the highest observed quota that keeps
   the frame time within 10% of the best observed one, among those that keep
   25% of the background work at 100%. It needs observations at 100%: without
   them the load has no target, and its steps no label.
5. **The label** of a step is #81's: the allowed change (−10, −5, 0, +5, +10)
   that goes towards its load's target from its quota.

The model is trained on these labels with #81's loss (#476). Nothing here
adds a threshold: what is new is only that the curves are those of real use,
and that they are incomplete where nobody went.

**What it gets wrong, by construction.** A load with no observations below
some quota cannot place its target below it. So the label is right only where
the policy has gone, and the signal leans towards the quotas already tried.
Exploration is there to widen them. Labels of loads with too few levels are
kept, but counted, so that #476 can weigh them.

## Exploration

While the model learns, **the rule stays in charge** (`cpuadapt active rule`,
#83), and now and then a change of its own is tried around the rule's choice:

- **only ±5 points** from the quota the rule would leave, never more;
- **never below the floor** of 20%, never above 100%;
- **never while the program in use is slow**: not when the rule itself wants
  to lower the quota, nor while the pilot is undoing a change;
- **at most one try every 30 windows**, with probability **p = 0.1** at each
  step when allowed;
- a try lasts the pilot's measurement (the skipped window and 5 more), then
  the rule decides again.

This changes what the service does by default: today it only observes. That
choice is not made here: exploration and the rule in charge stay **behind an
explicit command** until the cost below is known and accepted.

## Validation without KOs

`tools/cpu_learning_signal.py` replays #81's recorded sweeps
(`tools/fixtures/cpu_model_279/data.tar.xz`, the 50 runs of #279), as
`cpu_model_train.py` does: each window's signals are a recorded sample of the
scenario at the quota in force.

- **The rule** is #81's, with its thresholds chosen on the training scenarios.
- For each scenario, 180 windows, three seeds, with **p = 0, 0.05, 0.1 and
  0.2**. At each step the signal's label is worked out **only from what was
  seen so far**, and compared with the scenario's true label (#81's, from the
  whole sweep).
- **Agreement**: the share of steps whose label has the right direction
  (lower, keep, raise), and the share with the exact change. Steps with no
  label yet are counted apart.
- **Cost of exploring**: #81's regret of the run with exploration, against the
  rule alone.
- **Loads**: the grouping of point 2, applied to the recorded runs, should
  keep each run one load. Every split is counted.

Training, validation and evaluation scenarios are reported apart. Nothing is
chosen on the evaluation ones.

## Results

`python3 tools/cpu_learning_signal.py`, 2026-12-24, on the 50 recorded runs of
#279 (30 scenarios: 15 training, 5 validation, 10 evaluation). The rule's
thresholds chosen on the training scenarios are 20, 40 and 100 ms, as in #81.
Each figure is the mean over the scenarios of a set and three seeds; a run is
180 windows, #81's length.

| p | Set | Direction right | Exact change | Frame time vs the rule alone | Background work vs the rule alone | Regret | Regret, rule alone |
|---|---|---|---|---|---|---|---|
| 0 | training | 47.3% | 39.9% | — | — | 0.295 | 0.295 |
| 0 | validation | 62.7% | 62.0% | — | — | 0.252 | 0.252 |
| 0 | evaluation | 73.7% | 72.4% | — | — | 0.254 | 0.254 |
| 0.05 | training | 48.6% | 42.0% | +1.0% | +1.5% | 0.299 | 0.295 |
| 0.05 | validation | 62.6% | 61.6% | +2.9% | +3.7% | 0.273 | 0.252 |
| 0.05 | evaluation | 66.6% | 61.7% | +0.8% | +2.8% | 0.246 | 0.254 |
| **0.1** | training | 49.6% | 39.7% | +1.0% | +2.4% | 0.302 | 0.295 |
| **0.1** | validation | 59.7% | 59.6% | +2.9% | +4.0% | 0.259 | 0.252 |
| **0.1** | evaluation | 72.7% | 70.1% | +1.0% | +3.8% | 0.242 | 0.254 |
| 0.2 | training | 47.3% | 40.3% | +0.8% | +2.6% | 0.293 | 0.295 |
| 0.2 | validation | 62.2% | 61.6% | +3.2% | +2.9% | 0.276 | 0.252 |
| 0.2 | evaluation | 64.5% | 62.9% | +1.6% | +6.0% | 0.231 | 0.254 |

A positive frame time is slower; positive background work is more work.

- **In 3 minutes the signal is right in direction about half to three
  quarters of the time.** Every step had a label: the rule starts at 100%, so
  every load has observations there.
- **Exploring costs little**: with p = 0.1 the program draws 1–3% slower than
  under the rule alone, background work does 2–4% more, and the regret moves
  by less than its spread between seeds. **It barely helps either, in 3
  minutes**: one try every 30 windows gives about 4 tries a run.
- **Where it fails is the light programs** (`small-*`, training): the rule
  never lowers the quota for them, so the signal sees only 80–100% and puts
  their target there, while it is 20–50%. That is the rule's own blind spot
  (#81: "light programs that the rule's fixed thresholds miss"); ±5 points at
  a time do not reach far from it.
- **Loads**: the grouping did not split any of the 50 recorded runs, even
  with the quota down to 20% and up to 12 background threads.

### Afterwards: more time under one load

*Not decided before measuring*: the same signal and exploration, with runs of
15 and 30 minutes under one load. Nothing was chosen with it.

| Windows | p | Training | Validation | Evaluation |
|---|---|---|---|---|
| 900 | 0 | 62.7% | 81.9% | 92.9% |
| 900 | 0.1 | 72.1% | 78.0% | 92.9% |
| 1800 | 0 | 65.6% | 84.3% | 96.2% |
| 1800 | 0.1 | **76.7%** | 79.0% | 94.5% |

(direction right). With time the signal approaches the true label where the
rule goes, and exploration adds about 10 points where the rule does not go
(training, with the light programs).

### What this means for #476 and #478

- The labels are good where the rule has been, and poor where it has not. The
  model trained on them (#476) will at first learn the rule's habits; it can
  only do better than the rule where exploration has shown it something.
- So the model has to earn control in shadow (#478), with the gain measured on
  real outcomes, not on these labels.
- Wider exploration (±10 points, or more tries) would reach the light programs
  sooner, at a cost not measured here. It stays as written until #480 shows
  whether real use needs it.

## In KOs

Exploration is in the pilot (`cpu_adaptive_pilot.cpp`, `kExploreStep`,
`kExploreGap`, `kExplorePermille`), with the rule in charge: **KOs learns by
default**, as decided after the validation above (`cpuadapt.mode=learn` in
`/etc/services.cfg`; `cpuadapt observe` or `cpuadapt.mode=observe` to only
observe, `cpuadapt learn` to learn again). The status counts the tries
(`tries=`, and `tries_kept=` for lowerings that stayed); a record whose step
was a try says `explored=1`, and so does its experience on disk (flag 2,
[cpu_experience.md](cpu_experience.md)), so that #476 can tell them apart.
Each try also writes a line to the log (`CPU adaptive service: tried: -5`).

How a try goes through the pilot:

- it is a wish, like the rule's, acted on at the end of the pilot's next
  measurement, through the quota's control (bounds, cooldown, lease);
- a lowering stays only if it gains 10% in frame time, as any lowering of the
  pilot; 5 points rarely do, so most are taken back **after one measurement**
  (not the pilot's three), and a try taken back **does not lengthen the hold**
  that keeps the rule from lowering after a change that did not pay;
- the 30 windows between tries count from when a try is made, not from when
  it was chosen.

**Added in the kernel, after measuring**: tries only come **while background
work is running** (at least 5% of the CPU, the rule's own `kMinBackground`).
Without it the quota holds nothing back and a try teaches nothing. Every
scenario of #81 with a program drawing had a background load, so the
validation above is not affected.

Tests: `pilot_explores` in `telemetry_tests` (tries ±5 points at least 30
windows apart, taken back without holding the rule back, none with no program
drawing, no background work, or the rule wanting a change, and a lowering that
gains enough kept), and `cpu-learn-test` in QEMU.
