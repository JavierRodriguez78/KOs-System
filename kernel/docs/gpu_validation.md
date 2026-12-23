# Validating inference on the virtual GPU (#280)

The last step of the series #272: does running the adaptive service's models
on the virtual GPU help KOs, and what does it cost? The same models of #279,
on three hosts for the device, measured with the same steps and in alternate
order.

| Profile | QEMU | Who computes "on the GPU" |
|---|---|---|
| `cpu` | `-vga std`, no 3D device | nobody: every model runs on KOs's CPU, or not at all |
| `soft` | `-vga std -device virtio-gpu-gl-pci`, `GALLIUM_DRIVER=llvmpipe` | **the host's CPU**, through VirGL |
| `gpu` | the same, with Mesa's d3d12 over D3D12 (WSL) | the host's GPU, a GTX 1660 Ti here |

llvmpipe is never counted as a GPU. KOs itself says so:
`cpuadapt` shows `gpu_host=software` there, `reported` for a renderer that
names something else (a GPU, not proven by the guest) and `-` without a 3D
device. The host checks it independently ([who computed](#who-computed)).

## Procedure

[`tools/gpu_validation.py`](../../tools/gpu_validation.py)
(`cmake --build build --target gpu-validation`) boots each profile twice: in
the order `cpu soft gpu`, then `gpu soft cpu`. The second boot of each takes
the steps below in the opposite order. Nothing else should use the computer:
the tool waits until it is quiet, and repeats a boot if other work took more
than a core meanwhile (`--busy` skips both; the checks then hold, the times do
not).

1. **Sizes.** The ten models of #279 (`tools/fixtures/cpu_model_279`, 101 to
   68,869 parameters) are loaded one by one with `cpuadapt model file`. For
   each: where `auto` puts it, what one inference costs KOs's CPU on the CPU
   (`cpu_infer_us`, the fastest of five at load) and on the device
   (`gpu_cpu_us`), its latency on the device (`gpu_wait_us`, forced there
   with `cpuadapt run gpu`), and what it holds: `model_ram_kib`,
   `model_gpu_kib`, and the resources KOs has alive on the device with their
   backing in RAM (`gpu_resources`, `gpu_resource_kib`, `gpu_device_kib`).
2. **Blocks.** With the mouse moving, `cube3d 320 240 --software` (the
   program in use: the same on every profile, drawn by the CPU so that the
   device is free) spins for 24 s per block, in four states:

   | State | Model file |
   |---|---|
   | `none` | none (the built-in 6-8-5 still decides) |
   | `cpu` | 6-64-64-5 (4,933 parameters) forced on the CPU |
   | `gpu` | the same forced on the device |
   | `big` | 6-256-256-5 (68,869) in `auto`: too slow for the CPU |

   Order `none cpu gpu big big gpu cpu none`, then the reverse. Per block, the
   median of its whole one second windows after the first three: KOs's busy
   CPU, the input's p95 and cube3d's frame time ([telemetry](cpu_telemetry.md));
   on the host, QEMU's CPU, the CPU of QEMU's llvmpipe threads and nvidia-smi.
3. **Long run** (`--long 30`): one boot of `gpu` for 30 minutes. Every
   150 s the 6-256-256-5 is unloaded and loaded again, and
   `cube3d 320 240 --hardware --bench 40` draws on the device. At the end of
   each cycle: the kernel heap, the free frames, KOs's resources on the
   device, the card's used memory, the changes of side and the inferences.

## Thresholds

Set before measuring, on 2026-12-22, and kept in the tool:

| What | Threshold |
|---|---|
| The device is worth it for a size | an inference there costs KOs's CPU at least 2 times less than on the CPU (the rule of #278), with its latency under 300 ms (the service's deadline). The answer is the smallest size from which every larger one is worth it |
| The desktop does not get worse (each state against `none`, medians of the boots) | input p95 at most 5 ms higher; frame time at most 1.25 times; KOs's busy CPU at most 3 points higher; QEMU at most 0.25 cores more on the host |
| A model on the device | `model_ram_kib` 0; at most 64 KiB of KOs's RAM behind its resources; at most 2.5 times its weights in device memory |
| Who computed | `soft`: llvmpipe's threads ran at least 5 ms more in the `gpu` and `big` blocks than in `none`, no GPU driver in QEMU. `gpu`: QEMU holds D3D12, has no llvmpipe thread, and the card's memory grew when it started |
| Long run | from the end of the first cycle to the end of the last: heap at most 64 KiB more, free frames at most 512 KiB fewer, the card at most 32 MiB more; the same resources on the device at every cycle; at most 2 changes of side per cube3d; inferences on the device after every cube3d; no failure; every command answered |
| The default | it changes only if the measurements give a reason |

## Results

One run on 2026-12-23: QEMU 8.2, TCG with 2 vCPU and 512 MiB, an Intel
Core i7-9700F and a GTX 1660 Ti through WSL's D3D12, Mesa's llvmpipe 20.1
(LLVM 20.1.2, 256 bits). For the timed run the containers on the computer
were paused. The tool waited once, while another virtual machine ran. The
long run was `--busy`. Raw output: `--json` of the tool.

**The timed run passed every threshold. The long run passed every threshold
but one: one inference was late.**

### Who computed

| | `cpu` | `soft` | `gpu` |
|---|---|---|---|
| Renderer (KOs) | none, `gpu_host=-` | `LLVMPIPE`, `gpu_host=software` | `D3D12 (NVIDIA GeForce GTX 1660 Ti)`, `gpu_host=reported` |
| QEMU on the host | no GPU driver | no GPU driver; llvmpipe ran 77-79 ms per 24 s block with inferences, 0 without | `libd3d12`, `libd3d12core`, `libdxcore`; no llvmpipe thread; the card had 102 and 145 MiB more in use once QEMU started |

### Sizes

Medians of the two boots, in µs and KiB. `res` is the RAM behind KOs's
resources on the device, and `dev` is what they take there.

| Model | Parameters | CPU | `soft`: CPU cost, latency | `gpu`: CPU cost, latency | `auto` | RAM on the CPU | On the device: weights, `res`, `dev` |
|---|---|---|---|---|---|---|---|
| 6-8-5 | 101 | 17-18 | 339, 29,565 | 964, 25,792 | CPU (`small`) | 1 | 2, 24, 1 |
| 6-16-5 | 197 | 26-28 | 365, 29,608 | 996, 26,037 | CPU | 2 | 2, 24, 2 |
| 6-24-5 | 293 | 37-43 | 365, 29,864 | 629, 29,173 | CPU | 2 | 3, 24, 2 |
| 6-32-5 | 389 | 47-48 | 310, 29,815 | 611, 24,772 | CPU | 3 | 3, 24, 3 |
| 6-64-5 | 773 | 87-101 | 364, 29,604 | 535, 29,515 | CPU | 5 | 5, 24, 5 |
| 6-16-16-5 | 469 | 58-62 | 306, 29,391 | 986, 29,685 | CPU | 3 | 4, 28, 3 |
| 6-32-32-5 | 1,445 | 167-225 | 347, 29,674 | 1,017, 29,224 | CPU | 7 | 8, 28, 8 |
| 6-64-64-5 | 4,933 | 585-609 | 363, 29,777 | 680, 25,813 | CPU | 21 | 23, 28, 23 |
| 6-128-128-5 | 18,053 | 2,083-2,456 | 334, 29,948 | 939, 29,657 | device | 0 | 77, 28, 78 |
| 6-256-256-5 | 68,869 | 8,187-8,511 | 370, 29,436 | 959, 29,592 | device | 0 | 281, 28, 283 |

- **The device is worth it from 6-128-128-5 (18,053 parameters)**, on both
  hosts. 6-64-64-5 costs KOs's CPU 1.6 times less on llvmpipe and 0.9 times
  on the GTX 1660 Ti: less than the 2 times of the rule.
- **An inference on the device costs KOs's CPU 0.3 to 0.4 ms on llvmpipe and
  0.5 to 1 ms on the GTX 1660 Ti**, whatever the size. That is the emulated
  CPU's time in calls to the device, not the work.
- **Its latency is about 25 to 30 ms everywhere**, far under the 300 ms
  deadline. That is the 3D path's round trip in QEMU, not the computation.
- **The host's GPU is no faster than llvmpipe** at these sizes. It costs KOs
  more CPU per inference.
- `auto` puts the two largest on the device. Right after loading they wait
  for five quiet windows of the device (`waiting`), and then run there
  (`gpu-free` in the blocks). Without a 3D device, both are too slow for the
  CPU and do not run.
- **What a model holds**: none of KOs's RAM for the weights, 24-28 KiB behind
  its resources (the 256 KiB buffer that loads them is freed: before, it
  stayed for as long as the model did), and device memory equal to its
  weights (283 KiB for 281 KiB).

### Blocks

Medians of the boots, with cube3d drawing and the mouse moving. In every
profile the input's p95 is about 75 ms and the frame time 5 ms. That is TCG
with two virtual CPUs and the program in use, not the models.

| Profile | State | KOs's busy CPU | Input p95 (ms) | Frame (ms) | QEMU on the host (cores) | Inferences |
|---|---|---|---|---|---|---|
| `cpu` | `none` | 93.7% | 74.3 | 5.14 | 1.711 | 0 |
| | `cpu` | 93.6% | 73.7 | 5.10 | 1.711 | 165 |
| | `gpu`, `big` | 93.6% | 75.7, 74.1 | 5.07, 5.07 | 1.715, 1.713 | 0 (no device) |
| `soft` | `none` | 93.7% | 75.6 | 5.17 | 1.717 | 0 |
| | `cpu` | 93.7% | 75.4 | 5.12 | 1.720 | 161 |
| | `gpu` | 93.7% | 75.5 | 5.17 | 1.723 | 161 |
| | `big` | 93.7% | 75.2 | 5.15 | 1.722 | 162 |
| `gpu` | `none` | 93.7% | 74.6 | 5.09 | 1.723 | 0 |
| | `cpu` | 93.7% | 74.1 | 5.02 | 1.724 | 161 |
| | `gpu` | 93.8% | 75.5 | 5.11 | 1.729 | 159 |
| | `big` | 93.7% | 75.4 | 5.16 | 1.727 | 161 |

- **No state makes the desktop worse.** The largest differences against
  `none` are 1.4 ms of input p95, 1.01 times the frame time, 0.15 points of
  KOs's CPU and 0.006 cores of QEMU. The thresholds were 5 ms, 1.25 times,
  3 points and 0.25 cores.
- **One inference every 6 s is too little to see.** A 6-64-64-5 on the
  CPU costs 0.6 ms of it, and on the device 0.4 to 0.7 ms.
- **The models' work moves to the host's CPU on llvmpipe**: 77 to 79 ms in a
  24 s block, about 2 ms per inference.

### Long run

30 minutes of `gpu`, 12 cycles: 6-256-256-5 loaded again every 150 s, then
`cube3d --hardware --bench 40` on the device.

| | End of the first cycle | End of the last | Threshold |
|---|---|---|---|
| Kernel heap | 4,533 KiB | 4,536 KiB | at most 64 KiB more |
| Free frames | 112,948 KiB | 112,948 KiB | at most 512 KiB fewer |
| KOs's resources on the device | 12 (28 KiB of RAM, 283 KiB there) | the same, at every cycle | the same |
| The card's used memory | 1,353 MiB | 1,220 MiB | at most 32 MiB more |

- **Nothing grows** in KOs or on the card.
- **Two changes of side per cube3d** (off the device and back), in every
  cycle. The model went back to the device after every cube3d: 77 to 87
  inferences there per cycle. No `gpu_failures`, and every command was
  answered.
- **Not passed: one late inference.** In cycle 7, after cube3d had ended,
  one inference gave no scores before its deadline (`gpu-busy`). The service
  did what it should: it did not use it, left the device and came back (two
  more changes). The tool counts every inference without scores as a
  failure, and the threshold stays as it was set. The run was `--busy`, with
  other virtual machines on the computer.

### The default

**It does not change.** `cpuadapt run auto` stays the default, and so does
the built-in 6-8-5 on the CPU:

- The device only pays off from about 18,000 parameters. A model that large
  is already too slow for KOs's CPU, and the service had no trained one
  (#279: larger was not better).
- Below that, `auto` keeps every model on the CPU, as the measurements say.
- On the device, nothing gets worse: the desktop, the RAM and the long run.
  So `auto` keeps sending the large models there.
- On llvmpipe "the GPU" is the host's CPU. KOs now says so (`gpu_host`).

