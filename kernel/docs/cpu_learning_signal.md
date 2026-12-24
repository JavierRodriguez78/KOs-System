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

*To be filled in by the validation run.*
