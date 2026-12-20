# Computing on the virtual GPU (#273)

First step of running models on the GPU (#272): can KOs multiply matrices with
[virtio-gpu and VirGL](virtio_gpu.md), and from which size is it worth it?

**It can, and the results are right. It is not worth it for today's model**
of 101 parameters, which the CPU computes in about 0.02 ms and the GPU in 1 ms
or more. The GPU wins from some thousands of parameters under QEMU's
emulation, but only from about one or two million against a CPU at full
speed.

This is a measurement, not a feature: nothing in KOs computes on the GPU yet.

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
Without a 3D device or float textures, `gpucompute` says so and computes
nothing.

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
  Uploading 24 MiB of weights took 5 to 7 ms on llvmpipe and 41 to 113 ms on
  the GPU.
- The computer had other work around the runs; the tool waits for it to stop
  before each one.

## What the next steps must solve

- **Memory** (#275): each texture keeps its copy in KOs's RAM, at most 8 MiB
  for each and 32 MiB in all. The largest size here took 24 MiB of RAM.
- **Waiting** (#276): the calls hold the 3D lock with interrupts off, so the
  whole inference, and each layer's upload, stops that CPU. A fence of its own
  costs up to 10 ms, QEMU's polling, against 0.2 to 2.6 ms for reading the
  result, which already waits for the work.
- **A use** (#279): a service that decides once a second can afford the CPU
  for models of millions of parameters at full speed (22 ms a second, 2% of a
  CPU). The GPU pays off for larger models or more frequent inferences.

## Tests

- **Host** (`virtio_tests`): the command stream and the textures against a
  simulated device that computes only from what was bound; sizes, refusals at
  each step, a lost device, no memory, and nothing left behind. The shader
  itself only runs in QEMU.
- **QEMU** (`cmake --build build --target gpu-compute-profile`): without a 3D
  device, on llvmpipe and on the host's GPU.
