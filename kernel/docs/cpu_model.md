# The adaptive CPU model (#79)

The second piece of the adaptive CPU work (#77). Given one telemetry
sample ([CPU telemetry](cpu_telemetry.md), #80), a small perceptron scores
five changes to the background CPU quota: −10, −5, 0, +5 or +10 percentage
points from the quota in force. It only proposes. Applying a change is the
job of the adaptive service ([cpu_adaptive.md](cpu_adaptive.md), #82), through the quota's control
([cpu_quota.md](cpu_quota.md), #78). Nothing here touches the scheduler.

The code is in [`cpu_model.hpp`](../include/process/cpu_model.hpp) and
`kernel/src/process/cpu_model.cpp`: plain C++ with fixed buffers, no
allocation, no kernel calls and no ML library. The host tests build the
same files.

## The network

```
6 inputs ──(normalise)── 8 hidden, ReLU ── 5 scores ── decision
```

- **Inputs** (feature version 2), from a complete telemetry window:

  | # | Input | Unit | From the sample |
  |---|---|---|---|
  | 0 | CPU use | % | `cpu_permille / 10` |
  | 1 | ready tasks per CPU | tasks | `ready_tasks / cpus` |
  | 2 | frame time of the program in use | ms | `frame_us / 1000`; 0 when none draws; at most 1000 |
  | 3 | free RAM | % of the total | `ram_free_kib / ram_total_kib` |
  | 4 | background CPU | % of all ticks | `background_permille / 10` |
  | 5 | background quota in force | % | `quota_permille / 10` |

  Version 1 had the input latency p95 as input 2. The desktop runs at
  critical priority, so the background quota barely changes that latency;
  it does change how fast a normal program draws (#81).

  Each input is normalised as `(x − mean) / scale` before the first layer.
  The 6 means and 6 scales travel with the weights.
- **Parameters**: `w1` 8×6 = 48, `b1` 8, `w2` 5×8 = 40, `b2` 5. That makes
  **101 FP32 values, 404 bytes**. The issue says "105 … 420 bytes", but its
  own sum, 48 + 8 + 40 + 5, is 101: the 6 → 8 → 5 shape decides.
- **Weight file**: the 404 bytes are little-endian FP32 with no header, in
  the order `w1` (row by hidden unit: `w1[h][i]`), `b1`, `w2` (row by
  output: `w2[o][h]`), `b2`.
- **Model files**: larger models, and this one with a header, use the
  files of format 2 ([cpu_model_file.md](cpu_model_file.md), #274). They
  carry the shape, the versions, the normalization and a checksum.
- **Versions**: they travel outside the 404 bytes, in `ModelInfo`.
  - `format_version` is the byte layout.
  - `feature_version` is which inputs, in which units and order.
  - `model_version` is which training run made the weights (#81).
  - `trained` is 0 for test weights.

  A format or feature version other than the built-in one is refused.

## When nothing is proposed

`Infer` returns `proposed = false` and a change of 0 in each of these cases:

| Status | Cause |
|---|---|
| `NoModel` | Nothing loaded, or the last load failed (a failed load leaves no model) |
| `BadSize` | The weights are not exactly 404 bytes |
| `BadVersion` | The format or feature version is not the built-in one |
| `NotFinite` | A weight, bias, mean or scale is NaN or infinite |
| `BadNormalization` | A scale is zero or below |
| `IncompleteInput` | The window is incomplete, a signal is missing, or the quota is unknown (−1). Since #78 the sample always carries the quota in force |
| `NotFiniteInput` | An input is NaN or infinite |
| `NotFiniteOutput` | A score overflowed |

## Ties

Two scores within `1e-5` of the best count as tied. A tie goes, in order,
to: keep the quota, −5, +5, −10, +10. That is: keep the quota, then the
smaller change, then the lower quota.

## Floating point in the kernel

The model computes on the x87 FPU. The kernel is built for i386 without
SSE or MMX, so the FPU is the only floating-point unit it uses. This is
safe in a thread:

- The scheduler saves and restores each thread's x87 state at every switch
  (`fnsave`/`frstor`, `scheduler.cpp`).
- No interrupt handler uses floating point.

The virgl driver's kernel threads rely on the same guarantee. The model
must therefore never run in an interrupt handler. `cpumodel test` runs it
in the terminal's thread, and the QEMU test runs it while a background load
keeps both CPUs at 100%, so that thread is preempted throughout.

## Test weights and the reference

The weights trained in #81 did not beat the rule
([results](cpu_training.md#results)), so KOs does not load them. What it has
are test weights, to check the inference:

- [`tools/cpu_model_ref.py`](../../tools/cpu_model_ref.py) is an independent
  implementation in plain Python, in double precision. It makes
  deterministic **test** weights (`model_version` 0, `trained` 0, never for
  deciding).
- It also writes 32 input vectors and the scores it expects for them to
  [`cpu_model_testdata.hpp`](../include/process/cpu_model_testdata.hpp).
  The vectors include two real `cpustat` samples and cover all five
  actions, and each has a clear winner (a margin above 1e-3).
- `telemetry_tests` fails if the header is stale.

The C++ must match the reference within 1e-4 on every score and pick the
same action. The check is
[`cpu_model_check.cpp`](../src/process/cpu_model_check.cpp), and the same
code runs in both places:

- **On the host**: `cmake --build build --target telemetry_tests`.
- **In KOs**: `cpumodel test` in a terminal, and `cpu-telemetry-test` in QEMU.
  Since #274, `cpumodel test` also runs the model files' self-check.

Beyond the vectors, it checks:

- that loading refuses each fault in the table above (NaN and infinities
  at both ends of every layer);
- that a refused load leaves no model;
- that NaN and infinite inputs, and overflowing scores, give no proposal;
- the tie rule, with constant models;
- the inputs built from telemetry samples, including incomplete ones and
  ones without a quota;
- that inference is deterministic.

Results: on the host, 283 checks, 32/32 actions, a largest score error of
9.5e-7. In KOs under QEMU, the same.

```text
root@kos:/# cpumodel test
cpumodel: test checks=283 failed=0 first_line=0 vectors=32 actions=32 max_err_e9=953 PASS
root@kos:/# cpumodel
cpumodel: 6-8-5, 101 parameters, format 1, features 1. No trained weights loaded (#81): no change proposed. Last sample: usable
```
