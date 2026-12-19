# Training the adaptive CPU model (#81)

The model ([cpu_model.md](cpu_model.md)) proposes changes to the background
CPU quota ([cpu_quota.md](cpu_quota.md)). Its weights are made outside KOs,
from measurements taken in KOs under QEMU. Nothing is trained in KOs.

**Result: the model does not beat the rule** on the scenarios it was not
trained with ([results](#results)), so it stays without control of the quota.

## What it optimises

The program in use should draw smoothly, and background work should lose no
more than that needs.

The first objective was the desktop's input latency. Five sweeps of the quota
showed that lowering it does not help there: the desktop runs at critical
priority and already takes the CPU from background work. A program at normal
priority does gain. The game ceniza with 2 vCPU, two runs of 60 frames each:

| Background load | Quota 100% | Quota 20% | No load |
|---|---|---|---|
| 2 threads | 243 ms per frame | 160 ms | 145 ms |
| 8 threads | 469 ms per frame | 187 ms | 145 ms |

The signal is `frame_us` in [the telemetry](cpu_telemetry.md).

## The target

Decided before taking the data. For each scenario, the target is the highest
quota that

- keeps the frame time within 10% of the best one, and
- leaves background work at least 25% of what it does without a limit.

Without a program drawing, the target is 100%. Both curves are first made
monotonic (isotonic regression), because more quota cannot make the program
faster except as noise. A sample's label is the allowed change (−10, −5, 0,
+5, +10) that goes towards its scenario's target.

## Taking the data

```sh
python3 tools/cpu_model_collect.py ISO SEED DATA_DIR --game ceniza.uelf
```

- Each scenario boots KOs, starts a program that draws, starts the load, and
  runs `cpuquota sweep 6`: from 100% to 20% and back. One takes about 4.5
  minutes, and an interrupted collection goes on where it was.
- **13 scenarios are for training and 7 for evaluation**, never both. Only the
  evaluation has ceniza, 3 vCPU, and some mixes of CPUs and loads.
- Scenarios run one at a time. The tool waits while other work uses more than
  one core of the computer, and repeats a run that such work disturbed.
  `host_cores` in each file says how much there was.

## Training and comparing

```sh
python3 tools/cpu_model_train.py DATA_DIR --out OUT_DIR
```

Plain Python with fixed seeds: the same data give the same weights. The tool

1. trains the 6 → 8 → 5 network from several seeds and keeps the best one on
   the training scenarios;
2. chooses the rule's thresholds with the same scenarios, so that both
   start from the same information;
3. compares the normal policy (100%), the rule and the model on both sets.

The comparison replays recorded samples: in each window the policy sees one
taken at the quota in force. It is not the real closed loop, which is #83.
*Regret* adds the frame time over the target's and the background work lost
below it; 0 is the target itself.

## Results

Taken on 2026-12-19 in QEMU (TCG) on an Intel Core i7-9700F, one run per
scenario, with the adaptive service observing. The computer had other work that
day: the tool repeated the runs it disturbed.

| Mean regret (0 is best) | Normal (100%) | Rule | Model |
|---|---|---|---|
| 13 training scenarios | 0.766 | 0.264 | **0.125** |
| 7 evaluation scenarios | 0.634 | **0.238** | 0.256 |

| Evaluation scenario | Target | Frame time (ms): normal / rule / model | Background work: rule / model | Regret: rule / model |
|---|---|---|---|---|
| cube-2-3-fg1 | 20% | 268 / 175 / 171 | 50% / 48% | 0.17 / 0.14 |
| cube-3-6 | 35% | 122 / 75 / 72 | 47% / 40% | 0.18 / 0.25 |
| game-1-2 | 40% | 347 / 242 / 239 | 38% / 36% | 0.31 / 0.35 |
| game-2-2 | 35% | 422 / 262 / 259 | 50% / 48% | 0.23 / 0.25 |
| game-2-6 | 40% | 505 / 275 / 270 | 36% / 34% | 0.42 / 0.44 |
| game-4-8 | 40% | 434 / 250 / 244 | 39% / 38% | 0.36 / 0.37 |
| none-4-4 | 100% | - | 100% / 100% | 0.00 / 0.00 |

- Both are far better than the normal policy. The difference between them is
  small, and with one run per scenario it may be noise: what the data do not
  show is that the model is better.
- In training the model was clearly better, mostly on light programs
  (`small-*`) that the rule's fixed thresholds miss. Every evaluation program
  is slow, so that advantage is not tested here.
- Both go down to the 20% floor when the target is 35 to 40%: they take more
  from background work than the program needs. The active mode's check of the
  real gain ([cpu_adaptive.md](cpu_adaptive.md#the-active-mode)) is there for that.
- In training the model also changed its mind more: up to 22 reversals in a
  run of 180 windows, against none for the rule.

The rule's thresholds that came out, 20, 40 and 100 ms, are now in KOs. The
weights are in [`tools/cpu_model_v1.json`](../../tools/cpu_model_v1.json), for
reference: KOs does not load them.
