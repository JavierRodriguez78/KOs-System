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

## Larger models

#279 asked whether a network larger than 6 → 8 → 5 decides better. **It does
not**: validation chooses the smallest size, and no size beats the rule on
scenarios that were never used to choose anything. KOs keeps the rule, and
no model controls the quota.

### More data, three sets

One run per scenario lets a larger network memorise. #279 adds:

- a second run of the 20 scenarios of #81, and 10 new scenarios, all taken
  with **the same ISO and disk image as #81** so that the data do not mix
  versions of KOs (commit `c2a5ac2` with the adaptive service observing;
  `ceniza.uelf` `48ee74cb…`);
- two more programs compiled with kcc in that ISO: `cubo` (the textured cube
  of `/home/examples`, `86421759…`) and `ventana` (`12aca4d6…`), a light
  program that waits 16 ms between frames;
- a **validation** set. Whole scenarios are in one set only:

| Set | Scenarios | Programs | Used for |
|---|---|---|---|
| Training | 15 (13 with 2 runs) | cube3d 320×240 and 128×96, none | the weights and the rule's thresholds |
| Validation | 5 (1 run) | cubo, cube3d with 3 vCPU, none | the size, then the seed |
| Evaluation | 10 (7 with 2 runs) | ceniza, ventana, cube3d, none | only reported |

The 50 runs are in
[`tools/fixtures/cpu_model_279/data.tar.xz`](../../tools/fixtures/cpu_model_279/data.tar.xz).
To take them again:

```sh
python3 tools/cpu_model_collect.py ISO SEED DATA_DIR --game ceniza.uelf \
    --uelf cubo=cubo.uelf ventana=ventana.uelf [--first-run 1]
```

### Training every size the same way

```sh
tar xJf tools/fixtures/cpu_model_279/data.tar.xz
python3 tools/cpu_model_sizes.py data279 --out OUT_DIR
```

[`cpu_model_sizes.py`](../../tools/cpu_model_sizes.py) trains ten shapes, from
6-8-5 to 6-256-256-5, with the procedure, seeds (1 to 5) and epochs (60) of
#81; with 6-8-5 it gives exactly the weights of `cpu_model_train.py`. It
chooses the size whose seeds do best on validation on average, then that
size's best seed. Plain Python 3.12, about 35 minutes with 7 processes.

### Results

Mean regret (0 is best), as in [Results](#results), averaged over three
replays. For each size: mean ± standard deviation over the five seeds, and
their range.

| Policy | Parameters | Validation | Evaluation |
|---|---|---|---|
| Normal (100%) | - | 0.736 | 0.637 |
| Rule, 20/40/100 ms (chosen again with training; KOs has it) | - | 0.271 | 0.254 |
| v1, the model of #81 | 101 | 0.193 | 0.266 |
| **6-8-5 (chosen)** | 101 | **0.191** ± 0.011 (0.179–0.205) | 0.230 ± 0.022 (0.209–0.256) |
| 6-16-5 | 197 | 0.209 ± 0.016 (0.194–0.234) | 0.225 ± 0.019 (0.200–0.242) |
| 6-24-5 | 293 | 0.226 ± 0.008 (0.217–0.238) | 0.200 ± 0.024 (0.163–0.228) |
| 6-32-5 | 389 | 0.211 ± 0.005 (0.202–0.216) | 0.206 ± 0.026 (0.181–0.241) |
| 6-64-5 | 773 | 0.232 ± 0.022 (0.198–0.257) | 0.221 ± 0.022 (0.194–0.252) |
| 6-16-16-5 | 469 | 0.202 ± 0.007 (0.194–0.212) | 0.205 ± 0.011 (0.195–0.218) |
| 6-32-32-5 | 1445 | 0.233 ± 0.012 (0.217–0.244) | 0.219 ± 0.017 (0.200–0.243) |
| 6-64-64-5 | 4933 | 0.236 ± 0.019 (0.210–0.261) | 0.228 ± 0.009 (0.220–0.243) |
| 6-128-128-5 | 18053 | 0.229 ± 0.010 (0.216–0.238) | 0.222 ± 0.016 (0.202–0.237) |
| 6-256-256-5 | 68869 | 0.245 ± 0.020 (0.228–0.273) | 0.230 ± 0.007 (0.222–0.241) |

The chosen model, 6-8-5 from seed 5, against the rule and v1:

| Evaluation scenario | Target | Rule | v1 | 6-8-5, seed 5 |
|---|---|---|---|---|
| cube-2-3-fg1 | 20% | 0.19 | 0.16 | 0.36 |
| cube-3-6 | 35% | 0.17 | 0.17 | 0.12 |
| game-1-2 | 40% | 0.31 | 0.35 | 0.09 |
| game-2-2 | 35% | 0.21 | 0.23 | 0.23 |
| game-2-6 | 40% | 0.36 | 0.38 | 0.28 |
| game-4-8 | 40% | 0.30 | 0.32 | 0.32 |
| light-1-2 | 20% | 0.15 | 0.12 | 0.13 |
| light-2-6 | 45% | 0.37 | 0.41 | 0.21 |
| light-4-8 | 60% | 0.48 | 0.51 | 0.51 |
| none-4-4 | 100% | 0.00 | 0.00 | 0.00 |
| **Mean** | | **0.254** | 0.266 | **0.224** |

- **Larger is not better.** On validation, regret grows with the size, from
  0.191 to 0.245: more parameters learn the training scenarios, not the
  others. On evaluation the medium sizes (6-24-5, 6-32-5, 6-16-16-5) have
  the lowest means, but by less than the spread between seeds, and nothing
  chose them: picking them from the evaluation would be choosing with it.
- **No model is shown to beat the rule.** The chosen model is better in 5
  scenarios and worse in 4, and loses badly in `cube-2-3-fg1`. Its mean is
  0.029 lower, but the 95% bootstrap interval over the scenarios goes from
  −0.093 to +0.032: it includes no difference.
- More data did help the small model: retrained, 6-8-5 is at 0.230 on
  average, and v1 (one run per scenario) at 0.266.
- The light program `ventana` is slowed by background work too: with 1 vCPU
  its target is 20%. With 4 vCPU (target 60%) every policy goes too low.

For #280 and the GPU, sizes and files are ready even though none decides
better: the GPU becomes faster somewhere between 5,000 and 70,000
parameters ([gpu_compute.md](gpu_compute.md#results)), and 6-64-64-5 (4933)
and 6-256-256-5 (68869) are at both ends of that range.
The weights of every size, from its seed chosen with validation, are model
files of format 2 ([cpu_model_file.md](cpu_model_file.md)) in
[`tools/fixtures/cpu_model_279`](../../tools/fixtures/cpu_model_279), with
`cpu_models_279.json`: the procedure, the SHA-256 of every data file and
every score per seed. `cpu_model_sizes.py selftest`, in `telemetry_tests`,
checks the training against #81's and the files against that list.
