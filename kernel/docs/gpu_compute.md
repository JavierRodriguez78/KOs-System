# Computing on the virtual GPU (#273, #275, #276, #277)

First step of running models on the GPU (#272): can KOs multiply matrices with
[virtio-gpu and VirGL](virtio_gpu.md), and from which size is it worth it?

**It can, and the results are right. It is not worth it for today's model**
of 101 parameters, which the CPU computes in about 0.02 ms and the GPU in 1 ms
or more. The GPU wins from some thousands of parameters under QEMU's
emulation, but only from about one or two million against a CPU at full
speed.

[Model files](cpu_model_file.md) now run on the GPU with the CPU's results
([below](#models-on-the-gpu), #277). The adaptive service chooses between the
GPU and the CPU for them ([cpu_adaptive.md](cpu_adaptive.md#gpu-or-cpu), #278).

## Protected command and legacy laboratory (#426)

Normal protected KOs installs `/bin/gpucompute.uelf` and the command runs
in Ring 3, using a bounded synthetic recipe (matrix sides 8–64, at most
three layers and four inferences; model 6-N-5 with N up to 32).
Matrix fallback really computes in the isolated process. Memory verifies
the device's weights, posted uses the asynchronous ticket path, and
latency samples periodic bounded inferences. The model benchmark uses
a synthetic network, not the live adaptive service's weights. See
[System /bin](system-bin.md#protected-gpu-compute-benchmark-426) for the
permission and cleanup contract. The five modes and private resources
are exercised with 1 and 4 vCPU, no device and virtual VirGL.

The large-scale historical results, million-parameter workloads and
alternate desktop contention experiments described below refer to the
**explicit LEGACY graphical laboratory**, not permissions of the
production command. The manual `gpu-compute-profile`, `gpu-model-test`
and `gpu-async-latency` tools deliberately boot that laboratory and
verify the boot mode; the normal image stays protected.

## How it works

`y = max(0, W x)`, layer after layer, in 32-bit floats (`LayerProduct`,
[`virgl_compute.hpp`](../include/drivers/gpu/virgl_compute.hpp)):

- **Weights**: one RGBA32F texture for each layer, four columns in each texel.
- **Input and outputs**: textures one row high, four values in each texel.
- **A layer** is one triangle over its output texture. Each pixel computes
  four rows in a fragment shader.
- A layer's output is the next one's input, and stays on the device. Only the
  first input is sent and the last output read.

It needs float textures that can be sampled and drawn into. KOs reads that
from the capability set, as well as whether the host has compute shaders.
Without a 3D device or float textures, the legacy laboratory reports
that the device is unavailable; the protected command computes a CPU
reference instead.

## Fragment or compute shaders

Both were tried directly on the host with
[`tools/virgl_compute_paths.py`](../../tools/virgl_compute_paths.py). All
results were right. Milliseconds for one inference, one run:

| Parameters | llvmpipe: fragment | compute | GTX 1660 Ti: fragment | compute |
|---|---|---|---|---|
| 128 | 0.74 | 0.33 | 1.13 | 0.59 |
| 524,288 | 1.25 | 0.67 | 0.99 | 1.81 |
| 2,097,152 | 1.71 | 1.14 | 1.40 | 6.05 |
| 6,291,456 | 8.48 | 3.88 | 1.84 | 13.89 |

**Fragment shaders it is.** On the real GPU they are much faster for the
sizes that matter, they need less from the host, and KOs already sends them.
Why compute shaders are slow there was not looked into.

## Results in KOs

`gpucompute` in a terminal runs seven sizes and checks each against the CPU.
[`tools/gpu_compute_profile.py`](../../tools/gpu_compute_profile.py) runs it in
QEMU and checks on the host who computed. Taken on 2026-12-20 with QEMU 8.2
(TCG, 2 vCPU), an Intel Core i7-9700F and a GTX 1660 Ti through WSL's D3D12.
Milliseconds for one inference, medians of 9 (GPU) or 3 (CPU), in two passes:

| Parameters | GTX 1660 Ti | llvmpipe | KOs's CPU, emulated | CPU at full speed (estimate) |
|---|---|---|---|---|
| 128 | 3.6, 2.7 | 1.1, 0.9 | 0.02, 0.02 | 0.0003 |
| 2,048 | 3.1, 2.8 | 1.4, 1.1 | 0.3, 0.3 | 0.006 |
| 32,768 | 2.9, 3.7 | 1.6, 1.3 | 7.6, 4.9 | 0.12 |
| 131,072 | 5.2, 3.3 | 1.1, 1.5 | 19, 25 | 0.57 |
| 524,288 | 3.0, 4.0 | 1.5, 1.6 | 88, 91 | 1.5 |
| 2,097,152 | 3.1, 5.7 | 2.1, 2.0 | 456, 374 | 7.0 |
| 6,291,456 | 5.8, 12.6 | 7.0, 11.5 | 1242, 1152 | 22 |

- **Right**: the largest error was 1e-6 of the largest result. The limit, set
  before measuring, is 1e-4.
- **Emulation flatters the GPU.** TCG runs KOs's x87 code 40 to 60 times
  slower than the processor would, while the GPU's work leaves the emulator.
  The last column is the same C++ built with the kernel's optimisation level
  (none) and x87 maths, run on the host. KVM was not measured: this user has
  no access to `/dev/kvm`.
- **A fixed cost of 1 to 4 ms** for each inference dominates below a million
  parameters.
- **The first inference** takes 7 to 120 ms, with the shaders' compilation.
  Uploading 24 MiB of weights, then without reading them back (#275), took 5
  to 7 ms on llvmpipe and 41 to 113 ms on
  the GPU.
- The computer had other work around the runs; the tool waits for it to stop
  before each one.

## Weights only in the GPU's memory

A model's weights take no RAM in KOs once loaded (#275). `LoadWeights` asks a
source for 256 KiB of rows at a time and sends them through one buffer, which
every layer uses again. The texture has no guest memory of its own: see
[`Stage`](virtio_gpu.md#resources-transfers-and-fences). The device keeps the
contents after the loan, on llvmpipe and on the GTX 1660 Ti.

- **Each piece is a step of its own** with the device, so that the desktop
  can draw between them.
- **Every layer is read back** and its checksum compared. QEMU answers OK
  even if the host had no memory for the texture, so nothing else would tell.
- **Room**: a model may take what the host's card has available minus
  256 MiB, and at most 256 MiB in all. Without that figure (llvmpipe), only the
  second applies.
- **The buffer is freed** once every layer is loaded (#280), and made again
  only to check them. Before, its 256 KiB of guest memory stayed for as long
  as the model did.
- **On failure** the layer is freed. The caller closes the product, which
  frees the other layers, and uses the CPU.

`gpucompute memory` in a terminal checks it, with weights made as they are
asked for. One run on 2026-12-20, on the computer described above:

| | 24 MiB model | 96 MiB model |
|---|---|---|
| KOs's RAM, loaded (also the most during the load) | 321 KiB | 349 KiB |
| KOs's RAM, after unloading | 0 | 0 |
| Available memory the GTX 1660 Ti lost, loaded | 26.5 MiB | 98.5 MiB |
| the same, after unloading | 0 | 0 |
| 300 inferences with two inputs, largest error | 1.5e-6 | 1.8e-6 |
| Weights read back after them | intact | intact |
| Load, llvmpipe and GTX 1660 Ti | 2.8 s, 2.9 s | 9.7 s, 10.0 s |

- The card's figures are what VirGL reports to KOs. With llvmpipe the
  device's memory is the host's RAM, so that run says nothing about it.
- **No room**: with a limit of 16 MiB the 24 MiB model was refused at its fifth
  layer, everything was freed and the CPU computed the result.
- **Twenty loads in a row** lost no memory on either side.
- **Loading is slower than before**: 0.9 to 1.3 s for 24 MiB already in RAM,
  against 5 to 113 ms. The emulated CPU copies the weights and computes two
  checksums. Most of the 2.8 s above goes into making the weights. Other
  virtual machines were running during the GTX 1660 Ti's run.

## Without waiting for the GPU

`LayerProduct::Begin` sends an inference and returns; `Step`, called now and
then, sends the next parts and says when the result is there (#276). Between
calls the thread sleeps and the 3D lock is free.

- **Posted commands** (`Gpu3d::PostUpload`, `PostSubmit`, `PostDownload`,
  `Check`): each has a page of its own in the control queue, four at most. The
  device may answer them after others sent later.
- **Parts**: at most 2 million weights each, two with the device at once. The
  desktop and 3D programs send their work in between, and wait for no more
  than those.
- **The read goes alone**, when the GPU has finished. QEMU stops while it
  reads, and KOs with it at the next device register it touches. Checking for
  an answer reads only memory for the same reason.
- **Deadline**: `Step` returns `Late` once the time given to `Begin` has
  passed, even if the device finished. `Cancel` gives up at once.
- **Late results are discarded.** What was sent cannot be taken back, so
  `Begin` says `Busy` until the device has returned it. Until then the input
  and output memory is the device's.
- **Lost device**: a posted command not answered in 5 seconds means the
  device is lost. It is reset, as after any command without an answer.

The thread that calls `Step` must run soon after it wakes, seven or so times
for each inference. Give it high priority and any CPU (it hardly runs), and
`TryWith3d`, which waits for the 3D lock with interrupts on. A normal thread on
CPU 0 took over a second for each inference while `cube3d`'s frames were
copied back, against 0.12 s: the desktop was redrawing there all the time.

Other 3D calls, such as the desktop's, still wait for their own commands with
interrupts off. `GPU` in the widget does not count posted work.

`gpucompute posted` checks results, deadlines and cancellations.
[`tools/gpu_async_latency.py`](../../tools/gpu_async_latency.py) compares the
input latency and `cube3d`'s frame time with and without inferences, four a
second of the 96 MiB model.

Medians of 8 blocks each way in two boots, on 2026-12-20, TCG with 2 vCPU. The
limits, set before measuring, were 5 ms more for the input and 25% more for
the frame; all four pass:

| Profile | Input p95, ms: without | with | Frame, ms: without | with | Change |
|---|---|---|---|---|---|
| llvmpipe, desktop on the device | 80.7 | 85.0 | 2.20 | 2.51 | +14% |
| llvmpipe, frames copied back | 86.2 | 87.7 | 4.13 | 4.51 | +9% |
| GTX 1660 Ti, desktop on the device | 85.2 | 75.9 | 3.97 | 3.91 | -1% |
| GTX 1660 Ti, frames copied back | 84.1 | 84.6 | 8.22 | 8.85 | +8% |

- All 1263 inferences were right, in 70 to 88 ms each (medians of the blocks).
- **The input's figure is coarse.** Blocks of the same kind go from 40 to
  130 ms: a change of a few milliseconds cannot be told from noise.
- **Interrupts off**: the longest call of an inference took 26 ms, and most
  blocks stayed under 10. It sends commands and does not wait for the GPU, but
  QEMU may be busy when KOs tells it that there is work.

## Models on the GPU

A model file of format 2 ([`cpu_model_file.md`](cpu_model_file.md)) runs on
the GPU as on the CPU (#277, `ModelProduct`,
[`virgl_model.hpp`](../include/drivers/gpu/virgl_model.hpp)). The GPU does
everything up to the five scores: the normalization, each layer's product,
its biases and its activation. The CPU sends the six inputs, reads the scores
and chooses the action with the same rules as `InferNet` (`Choose`).

### How

`LayerProduct` now takes layers of different sizes, and layers without the
max (a second fragment shader, identical but for its last instruction). The
rest comes from how the model is laid out:

- **A constant 1** follows the values of every vector. A layer's biases are
  one more column of weights, multiplied by that 1. One more row keeps the 1
  for the next layer; the max leaves it alone.
- **Widths** are the layer's units plus the 1, rounded up to four: 6 → 8,
  8 → 12, 1000 → 1004.
- **The normalization** is two layers without the max: first `x - mean`
  (weights 1 and `-mean`), then `x / scale` (a diagonal of `1 / scale`). The
  subtraction is then rounded once, as on the CPU.
- **The scores** layer has no max either. Hidden layers do.

So a model of L layers is L + 2 products, at most 10. Up to 2 million weights
go to the device at a time, as with the other products. Values between
layers stay in the GPU's memory.

### Checks

- **Scores**: they must agree with the CPU's within 1e-4 of the largest score
  (or of 1e-3, if all are smaller). Where the CPU's best leads the next by
  more than twice that, the action must be the same. Both limits were set
  before measuring.
- **Traffic**: per inference, one upload (the inputs) and one download (two
  texels: the five scores, the 1 and padding). `LayerProduct::GetTraffic`
  counts what the inferences asked of the device; the host tests also count,
  on the simulated device, which resources were read.
- **Not finite**: an input that is not finite is refused before anything is
  sent, and nothing is proposed (`NotFiniteInput`). Scores that are not
  finite propose nothing (`NotFiniteOutput`). The same as on the CPU.

### The boot check

After boot, a thread (`gpu-model-check`, high priority, any CPU) runs two
made-up models on the GPU and on the CPU: today's shape (6-8-5) and
6-48-48-48-5, four inferences each. It takes about 0.2 to 0.3 s in QEMU.
Models may run on the GPU only if it passes (`modelgpu::Ready()`,
[`model_gpu.hpp`](../include/drivers/gpu/model_gpu.hpp)). If it fails, or
there is no 3D device, models run on the CPU. The serial log says which
(`virtio-gpu.models`), and so does `gpuinfo`.

### Results

`gpucompute model` runs five shapes, from today's to about a million
parameters. Each gets 20 inferences waiting for the GPU and 5 without, all
compared with `InferNet`. It also checks the non-finite cases.
[`tools/gpu_model_test.py`](../../tools/gpu_model_test.py) runs it in QEMU and
checks on the host who computed.

One run on 2026-12-21: QEMU 8.2 (TCG, 2 vCPU), an Intel Core i7-9700F and a
GTX 1660 Ti through WSL's D3D12. Other virtual machines and containers were
running (`--busy`), so the times are rough. Milliseconds: load, first
inference, then medians.

| Shape | Parameters | On the GPU | llvmpipe: load, first, inference | GTX 1660 Ti: load, first, inference | KOs's CPU, emulated | Largest error, either |
|---|---|---|---|---|---|---|
| 6-8-5 | 101 | 1 KiB | 18, 74, 2.3 | 119, 36, 4.1 | 0.03 | 4.9e-7 |
| 6-64-64-5 | 4,933 | 22 KiB | 92, 9.7, 2.3 | 119, 30, 2.3 | 0.6 | 4.8e-7 |
| 6-256-256-5 | 68,869 | 280 KiB | 25, 8.4, 3.0 | 65, 29, 3.8 | 9 | 1.5e-6 |
| 6-512-512-512-5 | 531,461 | 2,112 KiB | 92, 9.9, 3.6 | 226, 32, 5.3 | 73 | 8.3e-7 |
| 6-1000-1000-5 | 1,013,005 | 4,000 KiB | 148, 8.3, 3.5 | 313, 36, 5.4 | 136 to 146 | 1.4e-6 |

- **All 100 inferences of each run agreed** with the CPU and chose the same
  action. The non-finite cases proposed nothing on either side, and no
  resource was left on the device.
- **The largest error** was 1.5e-6 of the largest score, against the limit of
  1e-4.
- **Only the inputs and the scores moved** in every inference.
- **Not computed on the GPU**: without a virtio-gpu, the boot check and
  `gpucompute` say so and the CPU computes.
- **2 to 5 ms an inference**, of the same order as the square products
  above: the extra layers and the biases cost little.
- **The GPU is faster from somewhere between 5,000 and 70,000 parameters**,
  against KOs's emulated CPU. As above, a CPU at full speed is 40 to 60
  times faster than the emulated one.

### Limits

- **The weights come from RAM.** `ModelProduct` loads them from a `Net`, which
  `LoadNet` filled. The `Net` may be freed afterwards, but a model the CPU may
  have to compute instead keeps its copy ([#278](cpu_adaptive.md#gpu-or-cpu)).
- **Ties**: within the tolerance the GPU may choose another action than the
  CPU, as when two scores are almost equal. The comparison allows it.

## What the next steps must solve

- **A use** (#279): a service that decides once a second can afford the CPU
  for models of millions of parameters at full speed (22 ms a second, 2% of a
  CPU). The GPU pays off for larger models or more frequent inferences.

## Tests

- **Host** (`virtio_tests`): the command stream and the textures against a
  simulated device that computes only from what was bound; sizes, refusals at
  each step, a lost device, no memory, and nothing left behind; weights
  loaded by pieces, and a device that runs out of memory without saying so;
  posted work by parts, late, cancelled, refused, lost, without room, or
  closed while the device has it. Models (#277): eight shapes against
  `InferNet`, waiting and posted; what was read from the device; non-finite
  inputs and scores; no room; the boot check, and a device that gets the
  linear shader wrong. The shaders themselves only run in QEMU.
- **QEMU** (`cmake --build build --target gpu-compute-profile`): without a 3D
  device, on llvmpipe and on the host's GPU. Models: `--target gpu-model-test`,
  the same three profiles.
