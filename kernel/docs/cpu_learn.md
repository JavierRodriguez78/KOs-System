# Training the CPU model inside KOs (#476)

The third piece of the series that lets the CPU model learn inside KOs from
its real use (#473). Until now the weights were made outside KOs, by
`tools/cpu_model_train.py` (#81). Now KOs trains them itself:

- from the experiences on disk ([cpu_experience.md](cpu_experience.md), #474),
- labelled with the learning signal ([cpu_learning_signal.md](cpu_learning_signal.md), #475),
- by mini-batch gradient descent on the 6-8-5 model ([cpu_model.md](cpu_model.md), #79),
- in a thread at low priority that only works while the computer is idle.

**What it makes is a candidate.** It is kept in memory and decides nothing:
the shadow evaluation (#478) says whether it may. Each one is kept on disk
and loaded at the next boot ([learned weights](cpu_weights.md), #477).

## A run

1. **Reads** the newest experiences: those numbered within the newest 2048
   (34 minutes of use), from the store's segments, oldest first. Damaged
   records are counted and left out.
2. **Labels** them as #475 says (`Label`, the same as
   `cpu_learning_signal.label_records`): split into loads, curves per load,
   the target quota and the change towards it.
3. **Builds the rows**: the model's six inputs from each labelled record
   (`cpumodel::Features`, the inputs the model sees), the label, and a weight.
   Every load weighs the same, and so does every label over all (#81's
   `dataset()`).
4. **Trains**, one batch at a time, and only when the computer is idle.
5. If all went well, **the candidate** replaces the last one, whole.

It does not train, and says why in its state, when:

| State | |
|---|---|
| `no-store` | no segment could be read |
| `bad-data` | over 10% of the records read were damaged |
| `no-data` | fewer than 256 labelled rows, or fewer than 2 different labels |
| `not-finite` | a weight became NaN or infinite: nothing is kept |

## The training

Decided before measuring (`cpu_learn.hpp`):

| | |
|---|---|
| model | 6-8-5, ReLU, softmax cross-entropy (#81's loss) |
| optimiser | Adam (0.9, 0.999, 1e-8), weight decay 1e-4, as #81 |
| rate | 0.01, falling linearly to 0.01 / 30 |
| batch, epochs | 64 rows, 30 epochs |
| inputs | normalised as #81's model (`kMean`, `kScale`), which the weights keep |
| start | uniform, ±sqrt(6/6) for the first layer and ±sqrt(3/8) for the second; biases 0.1 and 0; xorshift32 |
| order | shuffled at each epoch (Fisher-Yates, xorshift32) |
| numbers | doubles while training, FP32 weights at the end |

There is no maths library in the kernel. The training needs only a square
root (`fsqrt`) and `exp`, for the softmax: `ExpNeg` is written out
(range reduction with ln 2 in two parts, a 13-term series), within 3e-16 of
the C library's.

## Its thread

`cpu-learn`, at `PRIORITY_LOW`, started with the adaptive service. Decided
before measuring (`cpu_learn_service.hpp`):

- **the first run** 2 minutes after boot; then **every 15 minutes**, if 300
  records or more were written since the last;
- **only while idle**: the last telemetry sample at 50% CPU use or less.
  Otherwise it waits, and counts it (`train_waits`);
- **a batch, then 20 ms of sleep**;
- **at most 3 s of its own CPU time in any minute** (5% of one CPU), measured
  as each batch's wall time, an upper bound;
- **its memory is fixed**: 2048 records, 2048 rows, the trainer and the
  candidate, checked at compile time (under 256 KiB).

A run reads the store while the writer may be writing it. Each read holds the
filesystem's lock; a record caught halfway reads as damaged.

**Stopping halfway leaves no half weights**: the trainer works on its own
copy; the candidate changes only when a run ends with every weight finite.
`cpuadapt train stop` ends a run between two batches; a reboot loses only the
run; the candidates before it are on disk ([cpu_weights.md](cpu_weights.md)).

## Commands and state

| Command | |
|---|---|
| `cpuadapt train` | a run as soon as the computer is idle, without waiting for its time |
| `cpuadapt train stop` | ends the run in progress |

`cpuadapt` ends its status with the trainer's:

```
train=done train_runs=1 candidate=1 train_rows=1832 train_loads=7 train_bad=0 labels=984/118/290/126/314
epoch=30/30 batches=870/870 accuracy=87.7 batch_us=2591 max_batch_us=9982 minute_cpu_ms=1370 train_waits=0
```

`labels` counts the rows per change: −10, −5, keep, +5, +10. `accuracy` is
the share of the rows whose label the candidate picks: how well it learned
the signal, not whether it does better than the rule (#478). The log says
when a candidate is ready (`CPU model training: candidate 1 from 1832 rows,
accuracy 87.7%`).

## Tests

- **Host** (`telemetry_tests`): `test_cpu_learn.cpp` checks `ExpNeg`, the
  labels against the cases of #475, the loads, the rows and their minimums,
  reading a store that wrapped round with a damaged record, the training (the
  same weights when started again halfway, others with another seed, a NaN
  that stops it and keeps nothing).
- **Against Python**: `tools/cpu_learn.py` is an independent implementation.
  `cpu_learn.py compare` makes up experiences (`synth`), and the C++ and the
  Python must give the same state, counts and labels, and the same weights
  within 1e-6. They differ by under 5e-9.
- **QEMU** (`cpu-learn-train-test`): made-up experiences on the disk,
  `cpuadapt train`, and the kernel's dataset, accuracy, budgets, the desktop's
  input latency and `train stop`.

## Results

`cpu-learn-train-test`, 2 vCPUs under TCG, 2026-12-24: 1800 made-up records
plus the boot's own 32, 1832 rows in 7 loads.

| | |
|---|---|
| a run | 870 batches in 30 epochs, in under a minute (20 ms of sleep after each) |
| a batch | 2.6 ms, at most 10 ms |
| CPU in the busiest minute | 1.4 s (budget 3 s) |
| candidate's accuracy | 87.7% (Python on the same files, without the boot's records: 84.9%) |
| input latency p95, median | 57 ms before, 40 ms while training |

The latency was no worse while training; the difference is the noise of
QEMU, not an improvement.
