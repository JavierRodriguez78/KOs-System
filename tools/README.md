# Tools

This folder contains utility scripts used during development. They run on
the host and need only Python 3 and its standard library (`make_ogg.py`
also uses the system's libvorbisenc, through ctypes).

| Script | What it does |
|---|---|
| `cpu_telemetry_test.py` | The CPU telemetry (`cpustat`) in QEMU: samples at rest and during `cpuload`, with mouse input the whole time; checks units, windows, background counters, input latency and the sampler's cost, and runs `cpumodel test` under load (`cpu-telemetry-test`, [cpu_telemetry.md](../kernel/docs/cpu_telemetry.md)) |
| `cpu_quota_test.py` | The background CPU quota (`cpuquota`) in QEMU under a reproducible load: off by default, refusals (cooldown, invalid action or lease), the 20% floor, background CPU within the quota while a foreground thread keeps its CPU, lapse and `off` back to 100% (`cpu-quota-test`, [cpu_quota.md](../kernel/docs/cpu_quota.md)) |
| `cpu_model_file.py` | Model files of format 2 (#274): an independent reader and writer; `convert` a 6-8-5 model of #81, `random` test weights of any shape, `info`, `selftest` ([cpu_model_file.md](../kernel/docs/cpu_model_file.md)) |
| `cpu_model_file_test.py` | Model files in QEMU: the self-check and loading valid and damaged files from the disk ([cpu_model_file.md](../kernel/docs/cpu_model_file.md)) |
| `cpu_model_sizes.py` | Trains CPU models of several sizes with the same procedure, chooses with validation and compares them with the rule on the evaluation (#279); `selftest` checks the training and the published files ([cpu_training.md](../kernel/docs/cpu_training.md#larger-models)) |
| `cpu_model_ref.py` | Independent Python reference of the CPU model (#79): makes its test weights and the expected scores in `cpu_model_testdata.hpp`; `--check` fails if that header is stale ([cpu_model.md](../kernel/docs/cpu_model.md)) |
| `cpu_adaptive_test.py` | The adaptive CPU service in QEMU, observing: its records against the telemetry, proposals against the Python reference, stopping and starting, a quota never touched, and input latency with and without it (`cpu-adaptive-test`, [cpu_adaptive.md](../kernel/docs/cpu_adaptive.md)) |
| `cpu_adaptive_active_test.py` | Its active mode: one change at a time within bounds, and back to 100% when the program is no longer in front (`cpu-adaptive-active-test`) |
| `cpu_adaptive_compare.py` | Measures the normal policy against the rule in QEMU, with a program drawing under steady loads and bursts. About 5 minutes a run; nothing else should use the computer |
| `cpu_adaptive_latency.py` | Measures the input latency with the service on and off, in alternating order |
| `gpu_async_latency.py` | Input latency and `cube3d`'s frame time with and without inferences on VirGL, in alternate blocks (`gpu-async-latency`, [gpu_compute.md](../kernel/docs/gpu_compute.md)) |
| `gpu_validation.py` | Inference on the CPU, on VirGL over llvmpipe and over the host's GPU: CPU, RAM, device memory, input latency and frame time, who computed, and a long run (`gpu-validation`, [gpu_validation.md](../kernel/docs/gpu_validation.md)) |
| `gpu_compute_profile.py` | Large legacy research matrix products on VirGL against the CPU in explicit LEGACY QEMU (`gpucompute`), checked and timed, who really computed, and the memory of models kept on the GPU only (`gpu-compute-profile`, [gpu_compute.md](../kernel/docs/gpu_compute.md)) |
| `ring3_gpu_compute_test.py` | Protected installed gpucompute: CPU reference and virtual device, limits, exact permissions, cancellation, and context cleanup (`ring3-gpu-compute-test`) |
| `virgl_compute_paths.py` | Fragment against compute shaders for those products, on the host's libvirglrenderer without KOs |
| `gpu_profile.py` | `cube3d` on the CPU, on VirGL over llvmpipe and on VirGL over the host's GPU, with and without copying frames back; checks from the host (QEMU's libraries and devices, `nvidia-smi`) who really drew (`gpu-profile`, [virtio_gpu.md](../kernel/docs/virtio_gpu.md#host-gpu-or-host-cpu)) |
| `audio_test.py` | Audio checks in QEMU: `run` boots the ISO headless with Intel HDA writing to a WAV, has KOs play a tone and checks its frequency and duration (the `audio-test` CMake target). `check` checks a WAV captured before, and `tones` checks that several tones played at once (the mixer) |
| `make_wav.py` | WAV files for `playwav`: `tone` (any rate, mono or stereo, optional frame counter), `chime` (the startup sound, `disk/usr/share/sounds/startup.wav`, written again byte for byte), `broken` (truncated, inconsistent and unsupported files) and `compare` (a 48 kHz QEMU capture against its counter file, sample by sample) |
| `make_ogg.py` | Ogg Vorbis files for `playogg`: `song` (the test tune, `disk/usr/share/sounds/faro.ogg`, and its PCM), `encode` (any 16-bit WAV), `broken` (cut, damaged, other formats) and `compare` (the SNR of a QEMU capture against the PCM). Encodes with the host's libvorbisenc through ctypes |
| `draw_faro_atlas.py` | Paints the original BMP atlas of the Faro de Bruma game (`disk/home/examples/faro-art.bmp`) |
| `ring3_faro_test.py` | Protected IDE F5/F9, project-specific atlas, menus, keyboard, reset and exit in QEMU (`ring3-faro-test`; configure with `-DKOS_RING3_KCC_TEST=ON`) |
| `ring3_audio_apps_test.py` | Protected audio commands, captured HDA tone/WAV/Ogg, cancellation and no-device failures (`ring3-audio-apps-test`; needs QEMU, mtools and libvorbisenc) |
| `ring3_player_test.py` | Launch Music Player from the Applications menu in QEMU; verify WAV/Ogg capture, stop/close, denied paths and no HDA (`ring3-player-test`) |
| `gen_worldmap.py` | Generates `kernel/src/ui/world_map_data.cpp` from Natural Earth data (public domain) |
| `analyze_unused.py` | Finds C++ symbols that may be unused (below) |

QEMU tests, each behind a CMake target. They boot KOs on a throwaway copy of
the disk (never `disk.img`) and drive it through QMP:

| Script | What it does |
|---|---|
| `disk_image.py` | Builds the FAT32 template (`build/images/kos-seed.img`) or the VFAT fixture, and creates the working `disk.img` only when it is missing (`diskimg`, `disk-local`, `diskimg-vfat-fixture`) |
| `vfat_image_test.py` | Checks a generated template and boots the isolated fixture, leaving `disk.img` untouched (`vfat-image-test`) |
| `vfat_read_test.sh`, `vfat_shell_test.py`, `vfat_explorer_test.py`, `vfat_kcc_test.py` | Long VFAT names read by the kernel, in both shells, in the file browser and in an IDE project (Faro), edits kept across reboots (`vfat-roundtrip-test`; the ISO needs `-DKOS_VFAT_READ_TEST=ON`) |
| `context_menu_test.py` | Real mouse clicks on the desktop's and programs' right-click menus (`context-menu-test`) |
| `start_menu_test.py` | The applications menu: its search, log out with a program window open, restart (`start-menu-test`) |
| `keyboard_layout_test.py` | The keyboard's layout: ES by default, the taskbar's button, saved and loaded again (`keyboard-layout-test`) |
| `shell_history_test.py` | Up and Down at the prompt, in text mode and a desktop terminal (`shell-history-test`) |
| `kos_keys.py` | The QMP keys that type each character on KOs's layout (ES or US), for the tools that type in KOs |
| `ide_project_wizard_test.py` | The desktop IDE's New Project wizard: cancel, collision, the tree menu (`ide-project-wizard-test`) |
| `text_ide_project_test.py` | The text-mode `ide` in VGA text mode, driven from the keyboard (`text-ide-project-test`) |
| `ring3_paging_test.py` | The Ring 3 paging probe, and with `--tss` the per-CPU TSS probe, with 1 and 4 CPUs and no writable disk (`ring3-paging-test`, `ring3-tss-test`) |

Examples:

```bash
python3 tools/make_wav.py chime disk/usr/share/sounds/startup.wav
python3 tools/make_wav.py tone song.wav --rate 44100 --channels 1 --seconds 30 --hz 440
python3 tools/make_wav.py broken broken-wavs/
MTOOLS_NO_VFAT=1 mcopy -o -i disk.img song.wav ::/HOME/SONG.WAV   # then: playwav /home/song.wav
python3 tools/audio_test.py run --iso build/mykernel.iso
python3 tools/make_ogg.py song faro.ogg --wav faro.wav
python3 tools/make_ogg.py compare faro.wav output/kos-audio.wav
```

## analyze_unused.py
A heuristic analyzer to find potentially unused C++ symbols (classes, free functions, and methods).

### Usage
Run against the source tree you want to analyze. For the kernel sources:

```bash
python3 tools/analyze_unused.py --root kernel/src
```

Or analyze the whole repo:

```bash
python3 tools/analyze_unused.py --root .
```

Optional threshold (default 0) to include rarely used symbols:

```bash
python3 tools/analyze_unused.py --root kernel/src --min-usages 1
```

### Notes
- This is a heuristic; it may report false positives for templates, macros, virtual dispatch, indirect calls, generated code, etc.
- It only scans files with extensions `.cpp`, `.hpp`, `.h`.

### Environment
- Requires Python 3.8+ (no external packages).
- On Linux:

```bash
python3 --version
python3 tools/analyze_unused.py --root kernel/src
```


* `ring3-presentation-bin-test` checks the bounded generated logo asset,
  the protected installed graphics and mouse applets in text and graphical shells,
  replacement-image denial, display ABI bounds, foreign-window isolation
  and clean closure at both 1 and 4 vCPU. Mouse control checks strict argument bounds,
  redacted diagnostics, unauthorized and forged requests, and calibration reset at actual logout.

For an intentionally slow ATA backend on a disposable QEMU network fixture,
set `KOS_TEST_ATA_READ_IOPS=2 KOS_TEST_ATA_WRITE_IOPS=1` when running
`ring3-browser-dns-test`. Only this opt-in stress run has a longer boot
allowance and removes the artificial throttle once boot configuration is
verified; the static IP/DNS settings, DNS seed checks, packet assertions
and command deadlines remain unchanged. The ordinary CI run also verifies
that the guest applied the exact static fixture instead of silently falling
back to DHCP/default settings.

* `ring3-hardware-diagnostics-test` exercises both installed HDA commands
  through real shells, including explicit legacy boot, absence, replacement,
  invalid arguments, playback, cancellation and reopening. An isolated WAV
  capture verifies 700 Hz and requested peak amplitude, with no host audio.
  No physical hardware result is claimed.

* `ring3-pipe-bin-test` tests installed pipe catalog applets, exact name and
  capacity limits, replacement denial, session switching, direct invalid ABI
  requests and fixed-slot reuse in QEMU 1/4 vCPU.

* `ring3-mqueue-bin-test` tests installed message queue catalog applets,
  ownership, count/byte quotas, exact ABI bounds and image replacement
  denial in actual text/graphical Ring 3 QEMU; the host catalog verifies
  stale sessions and 10,000 slot reuse cycles.

* `ring3-mqueue-payload-test` tests exact binary payload and sender PID,
  bounded capacity, no truncation, live targeted endpoint isolation,
  recipient reaping, cancellation, stale session and verified image
  denial in actual QEMU text/desktop at 1/4 vCPU.

`ring3-whoami-test` verifies exact authenticated account output in text and graphical consoles (root and ordinary user), private ELF self-identity ABI bounds and tampered installed image rejection on 1/4 vCPU.

* `ring3-account-admin-test`: verifies hidden account prompts, session authorization, persistence format, and private ELF denial at 1/4 vCPU.
