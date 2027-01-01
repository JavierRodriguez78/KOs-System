<div align="center">

# KOs-System

**A hobby operating system for 32-bit x86, written from scratch in C++17 and assembly.**

![Language](https://img.shields.io/badge/language-C%2B%2B17%20%2B%20ASM-blue)
![Architecture](https://img.shields.io/badge/arch-i386%20%7C%20x86--64%20(QEMU)-informational)
![Boot](https://img.shields.io/badge/boot-Multiboot%201%20%2F%202-success)
![Runs on](https://img.shields.io/badge/runs%20on-QEMU%20%7C%20Docker-orange)
![License](https://img.shields.io/badge/license-BSD--3--Clause-lightgrey)

<img src="docs/media/screenshot-faro.png" alt="KOs desktop with the Faro de Bruma game running beside its source code in the KCC IDE" width="860">

</div>

---

KOs-System is a hobby OS with its own kernel, drivers and graphical desktop.
It boots in QEMU and lets you explore a FAT32 disk, work in independent
terminal tabs, listen to WAV and Ogg Vorbis, and write, build and run C
programs inside the guest. The main target is **32-bit x86**; a native
[x86-64 port](#architectures-i386-and-x86-64) boots in QEMU alongside it.
This is a learning project, not a production OS.

**Current status (27 December 2026):** protected Ring 3 is the default.
The Intel e1000/IPv4/TCP offline integration matrix has passed all 13
groups (59/59 required stages) in QEMU TCG with 1 and 4 vCPU. KOs Browser
0.1 reads public HTTP(S) pages, with TLS 1.3, isolated QuickJS renderers
and bounded same-origin fetch. Portcheck, ipinfo, interactive help and
migrated system commands provide native protected diagnostics. The SMP
baseline now measures actual per-core activity and confirms CPU 0 affinity
as the bottleneck. PCI GPU inventory and bounded MMIO planning are in main;
physical AMD/NVIDIA acceleration, KVM/physical networking and final CI
performance validation remain in progress.

[Try it with Docker](#quick-start-with-docker) ·
[See it in action](#screenshots) ·
[Build from source](#building-from-source)

### Protected mode and legacy compatibility

The default GRUB entries boot in **protected mode**. Migrated commands
such as `ls`, `cat`, `top`, `ping` and `traceroute` run by name in
**Ring 3**. Their programs use scoped handles rather than kernel pointers.
Regular accounts can read shared examples and their own files, and write
only inside their private home. The built-in root file readers can
inspect the whole mounted FAT32 volume; that does not enable unrestricted
writes or allow old binaries to run.

The graphical IDE builds projects with `target=ring3` through
`kcc-user`, producing a `.uelf` in the user's private home. Both
**Faro de Bruma** and **Ceniza** can be compiled and played this way.
**Music Player** also runs in Ring 3, with its own window and PCM stream.

The text console also provides a trusted `ide` frontend that uses
`kcc-user`. Old standalone Ring 0 binaries and legacy external init
scripts still need an explicit **LEGACY** boot entry. Protected mode does
not fall back to Ring 0 when a program fails. Legacy mode is only for
trusted binaries and is not an isolation boundary.

### Architectures: i386 and x86-64

The full system (desktop, browser, network, audio, IDE and KCC) is the
**i386** build. The **x86-64** build is a separate native port (tracker
[#378](https://github.com/JavierRodriguez78/KOs-System/issues/378)), not a
replacement. It boots from BIOS and from UEFI, runs isolated ELF64 Ring 3
processes on several CPUs, and draws a first desktop. From its disk's data
partition it runs a shell, the file commands and a graphical program.

| Architecture | Firmware | vCPU | Compiles | Boots | Ring 3 | Drivers + desktop | Shell, files, window |
|---|---|---:|---|---|---|---|---|
| i386 | BIOS (SeaBIOS) | 1, 4 | yes | yes | yes | yes (i386 desktop) | yes |
| x86-64 | BIOS (SeaBIOS), test ISO | 1, 2, 4 | yes | yes | yes | not tested | n/a |
| x86-64 | UEFI (OVMF) | 1, 2, 4 | yes | yes | yes | yes (1, 4 vCPU) | yes (1, 4 vCPU) |

These are **QEMU results only** (TCG, SeaBIOS and OVMF). The CI checks
every cell on each change and publishes the serial logs and firmware
versions ([architecture matrix](kernel/docs/arch-matrix.md)).

What is *not* claimed:
- physical hardware (no PC has been tested with the x86-64 kernel);
- Secure Boot (the UEFI image is not signed);
- ARM;
- an installer.

The x86-64 build does not yet have the i386 desktop, browser, network,
audio, IDE or KCC. KCC emits i386 code only; an x86-64 backend is a
separate target
([what runs on x86-64](kernel/docs/x86_64-apps.md#host-ide-and-what-the-x86-64-build-does-not-run),
[build profiles](kernel/docs/arch-profiles.md)).

See [the Ring 3 design](kernel/docs/ring3.md),
[the syscall ABI](kernel/docs/user_syscall_abi.md) and
[the application migration notes](kernel/docs/ring3-app-migration.md).
Protected mode retains the actual private path `/home/users/UID`. The
shell displays it as `~` and the file browser displays the account name
(e.g. `root` for UID 0); this does not rename folders or change permissions.

## Table of contents

- [Screenshots](#screenshots)
- [Features](#features)
- [Quick start with Docker](#quick-start-with-docker)
- [Building from source](#building-from-source)
- [Running in QEMU](#running-in-qemu)
- [Using KOs](#using-kos)
- [Debugging](#debugging)
- [Project layout](#project-layout)
- [Continuous integration](#continuous-integration)
- [Roadmap](#roadmap)
- [Contributing](#contributing)
- [License](#license)

## Screenshots

Representative captures from QEMU with a fresh guest disk and protected boot.
The browser and Portcheck captures were taken on 27 December 2026 on main
(`e00254e`), at 4 vCPU, using built-in offline content and an isolated
synthetic Ethernet peer respectively. Other captures may show an earlier
layout. Click an image to open it at full size.

| Terminal tabs | KCC project |
|:---:|:---:|
| [<img src="docs/media/screenshot-terminal-tabs.png" width="420" alt="KOs desktop with two terminal tabs and a directory listing in the selected tab">](docs/media/screenshot-terminal-tabs.png) | [<img src="docs/media/screenshot-kcc-project.png" width="420" alt="Graphical KCC IDE with the Faro de Bruma project tree and C source">](docs/media/screenshot-kcc-project.png) |
| **Music Player** | **Faro de Bruma** |
| [<img src="docs/media/screenshot-music-player.png" width="420" alt="Music Player window playing the bundled Faro de Bruma Ogg track">](docs/media/screenshot-music-player.png) | [<img src="docs/media/screenshot-faro.png" width="420" alt="Faro de Bruma running in a KOs desktop window">](docs/media/screenshot-faro.png) |

| **KOs Browser 0.1** | **Portcheck (32 TCP ports)** |
|:---:|:---:|
| [<img src="docs/media/screenshot-browser-0.1.png" width="420" alt="KOs Browser 0.1 maximized showing the built-in JavaScript page with a completed script">](docs/media/screenshot-browser-0.1.png) | [<img src="docs/media/screenshot-portcheck-32.png" width="420" alt="Portcheck native window showing all 32 port rows and a passive OS hint from a synthetic peer">](docs/media/screenshot-portcheck-32.png) |

Portcheck is a controlled fixture (one open port, 30 refused ports and one
silent port); the image is not a scan of a real machine.

Also see the [login](docs/media/screenshot-login.png),
[process monitor](docs/media/screenshot-desktop.png),
[hardware dashboard](docs/media/screenshot-hardware.png) and
[file browser](docs/media/screenshot-files.png).

## Features

### Kernel core
- Multiboot 1 (text mode) and Multiboot 2 (graphics mode) boot through GRUB.
- GDT, IDT, PIC remapping, exception diagnostics and a PIT-driven system tick (100 Hz).
- Physical memory manager (bitmap), paging and a kernel heap.
- **One address space per program**: every program gets its own page directory, with a private 16 MiB program region and its own arguments and working directory, so programs in different terminals run at the same time.
- **Floating point in every thread**: the scheduler saves and restores each thread's x87 FPU state, so programs and their worker threads can compute in `float`/`double` at the same time (`fputest` checks it).
- **SMP:** up to 16 detected CPUs through ACPI/MADT and the local APIC. Explicit workers (`cpuload`, `smpbench`) can use all online cores. Most protected `/bin` programs and single-CPU kernel services remain pinned to CPU 0. `cpustat sched` reports measured halted time, runnable work, migrations and wake-ups without exposing task IDs. The [#320 baseline](kernel/docs/smp.md#measuring-how-work-spreads) quantifies the bottleneck; dynamic placement and Ring 3 migration are tracked in [#319](https://github.com/JavierRodriguez78/KOs-System/issues/319).
- **User mode (Ring 3) by default**: external programs run isolated in Ring 3, each in its own address space, and talk to the kernel only through a versioned system call ABI with handles (console, files, windows, sound, network diagnostics). A program's fault ends only that program, and its pages are freed when it exits. Old Ring 0 programs need the explicit **LEGACY** boot entry ([Ring 3 design](kernel/docs/ring3.md), [system calls](kernel/docs/user_syscall_abi.md)).
- Boot stages with timing summary, kernel panic handling and a serial console for logs.

### Processes and multitasking
- **Preemptive priority scheduler** with real context switches: the timer preempts, and `yield`, `sleep`, `block` and `exit` switch through a software interrupt.
- Five priority levels with time slices, plus an idle thread per CPU that halts it.
- Threads, mutexes, semaphores, condition variables, pipes and message queues.
- Protected `ps` and `threads` show UID-scoped process/thread snapshots, public IDs, CPU, state and runtime; `kill`, `suspend`, `resume` enforce ownership (root can administer user processes, never kernel threads). Named pipes and message queues enforce session ownership and bounded resources. `sleep` uses scheduler waits, and the standalone `yield.uelf` yields its own child.
- ELF32 loaders: protected `.uelf` programs run in Ring 3 and release their resources on exit. The separate legacy loader handles trusted old `/bin/*.elf` programs.
- Per-terminal key queues and serialized filesystem access; some kernel services require CPU 0 and are not generally reentrant.

### Drivers
- PS/2 keyboard and mouse, including the **VMware absolute pointer** (the mouse stays in sync with the host cursor under QEMU). Spanish (default) or US [keyboard layout](kernel/docs/keyboard.md), chosen from the taskbar and saved on the disk.
- Shells keep the last 50 command lines of each terminal: <kbd>Up</kbd> and <kbd>Down</kbd> at the prompt walk them ([shell history](kernel/docs/shell_history.md)).
- ATA disk access with **FAT32** (and FAT16) filesystem support, including **VFAT long file names** (spaces, accents, UTF-8) with their 8.3 aliases kept, for creating, renaming and deleting files ([VFAT](kernel/docs/vfat.md)).
- Framebuffer graphics through VESA/Bochs VGA and a **VMware SVGA II** backend with a hardware cursor and accelerated screen updates. A **virtio-gpu with VirGL** draws 3D through the host renderer (GPU-backed or host software, with resources, fences, shaders, depth, culling and textures), and when it is the display the desktop is [composed by the GPU](kernel/docs/virtio_gpu.md#the-desktop-on-the-device).
- **Intel HD Audio**: controller reset, codec discovery, an analog output route and DMA playback ([HD Audio driver](kernel/docs/audio_hda.md)).
- PCI enumeration, RTC, Intel e1000 with bounded TX/RX rings and link recovery, Realtek network drivers in progress, and an early USB (UHCI/HID) stack. See the [network validation matrix](kernel/docs/e1000-platform-validation.md) for the distinction between QEMU TCG, KVM and physical cards.
- **Native GPU groundwork (#300):** read-only PCI display inventory (vendor/device/subsystem/revision, BAR types and 32/64-bit width, above-4-GiB diagnostics) is exposed through `gpuinfo`. A bounded MMIO mapping contract is host-tested, but KOs does not install native mappings, enable DMA or touch GPU registers yet. The available GTX 1660 Ti was inventoried from Windows; native boot and physical MMIO validation are still pending. [Native GPU plan](kernel/docs/gpu_native.md#pci-and-mmio-preparation-300).

### Desktop
- Compositor with a 1280×800 default mode, double buffering and redraws only when something changes.
- Login screen, movable windows, a taskbar (a click brings the window to the front, a second one minimizes it) and an application launcher fed by `.desktop` files (mouse or keyboard). Desktop icons can be dragged, swapped or sorted by name/category; their layout is saved to `/etc/ICONS.CFG` when writable.
- **Right-click context menus** on the desktop (Terminal, Files, IDE, Applications), in the file browser, in the IDE and in programs' own windows.
- Built-in apps: **IDE** for C programs and projects, **process monitor** (per-CPU meters, sortable thread list, end/stop/resume/priority), hardware dashboard (CPU, graphics with every display adapter and the GPU's 3D state, memory, storage, network, **audio**, PCI and controllers), file browser and clock.
- **File browser** with long names, a full-height scrollable list, Back/Forward/Up/Home/Refresh navigation and a parent folder row. Double-click `.c`, `.h`, `.txt` or `.kcc` to open the IDE; double-click an authorized `.uelf` or a recognized bundled program to launch it in a new terminal. It never loads an old Ring 0 ELF in protected mode. Context actions include copy/paste (single file, up to 1 MiB, no overwrite), rename, new folder and confirmed deletion ([file browser](kernel/docs/desktop_apps.md#file-browser)).
- **Date and Time** window with analog/digital clock, a monthly calendar and 70 time zones with daylight-saving rules. Automatic mode prefers the host zone in QEMU, then a country-based hint from the public address, then UTC; any explicit saved choice wins. The window shows the source of the automatic zone, desktop and login use local time, and the RTC remains UTC ([date and time](kernel/docs/date_time.md)).
- Desktop widgets, a row of equal tiles along the top that always stays behind the windows: network status (interface, link, DHCP/static, IP/prefix, gateway, MAC and DNS), CPU/memory load with history graphs (plus GPU use and VRAM when there is 3D), the [adaptive CPU model's neural network](kernel/docs/cpu_adaptive.md#on-the-desktop) at work, and the clock.
- Graphical terminal with independent tabs, a translucent background, and a scrollbar that appears when the pointer approaches the right edge. Both shells have output scrollback (PageUp/PageDown). The mouse wheel scrolls the terminal, IDE editor/tree/build output, file browser and process monitor; ABI 3 graphical applications receive vertical wheel events ([mouse input](kernel/docs/mouse.md)).

### Graphics for programs
- **2D API, `<kos/gfx.h>`** ([graphics API](kernel/docs/gfx_api.md)): ELF programs open their own windows (up to 4 each), present XRGB8888 frames and read keyboard, mouse, focus and close events. A stable C ABI: no framebuffer pointers, no compositor classes. Right-clicks reach the program, and `<kos/context_menu.h>` helps it draw its own menu. Try `gfxdemo`.
- **3D renderer, `<kos/gfx3d.h>`** ([3D renderer](kernel/docs/gfx3d.md)): 16.16 fixed point (no FPU), model/view/projection matrices, clipping against the view volume, back-face culling, a depth buffer and perspective-correct UV textures. It draws into the program's own buffer and shows it through the 2D API. Try `cube3d` to see which renderer is active and measure its frame rate on your host. It runs on the CPU, or on a virtual 3D device when QEMU provides VirGL (the host may render on a GPU or in software) ([virtio-gpu driver](kernel/docs/virtio_gpu.md)): `auto`, `software` and `hardware` modes, and the reason for the choice ([backends](kernel/docs/gfx3d.md#backends)). When the virtio-gpu is also the display, a 3D frame goes to the screen without being copied back to memory. `gpuinfo` shows the device's state, and programs read it with `kos_gpu_info()` (`<kos/gpu.h>`). `gputri` shows one turning in a window, and `gpuscene` a scene with depth and textures next to the CPU renderer's. `tools/gpu_profile.py` measures `cube3d` on the CPU, on llvmpipe and on the host's GPU, and checks from the host which of them drew ([host GPU or host CPU](kernel/docs/virtio_gpu.md#host-gpu-or-host-cpu)). Booted natively, 3D stays on the CPU ([native GPU](kernel/docs/gpu_native.md)).
- Both work from programs built with gcc and from programs compiled inside KOs with `kcc`; `/home/examples` has `ventana.c` (2D) and `cubo.c` (3D) to run from the IDE.

### Sound
- **Audio API, `<kos/audio.h>`** ([audio API](kernel/docs/audio_api.md)): programs open playback streams and write PCM frames. Up to eight streams play at once and are **mixed**, each with its own volume and mute, under a master volume. Mono is widened to stereo, and **44.1 kHz is converted** to the card's 48 kHz (and back), with exact duration and pitch.
- **`playwav`** ([WAV player](kernel/docs/playwav.md)) plays WAV files from the disk in blocks, so a file of several minutes uses as little memory as a short one. It refuses truncated or inconsistent files with the reason, and Esc stops it.
- **`playogg`** ([Ogg Vorbis player](kernel/docs/playogg.md)) plays compressed music: a 24 s song takes 158 KB instead of 4.5 MB. It decodes in the program (stb_vorbis), one checked Ogg page at a time, in fixed memory; a damaged or cut file stops with the reason.
- **Music Player** ([player](kernel/docs/player.md)): a window that lists the WAV and Ogg files on the disk and plays them with the mouse or the keyboard: play/pause (resuming where it paused), stop, previous/next, a progress bar to jump in WAV files, and volume. Open it from the application menu or with `player`.
- An original startup chime in `/usr/share/sounds/startup.wav`.
- The sound card shows in the hardware dashboard and in `lshw`. Protected `hdainfo` reports the scoped HDA inventory and `hdatone` plays a bounded, cancellable tone in Ring 3. In Docker sound plays through the host's PulseAudio (WSLg on Windows); physical-card playback remains unverified (#40).

### Shell and userland
- Shell with the same prompt and commands in text and graphics mode; system commands run in their own threads. Paths with spaces and accents work in quotes (`cd "/home/mi proyecto"`).
- **Verified `/bin/*.uelf` system commands:** file and shell utilities (`ls`, `cat`, `mkdir`, `mv`, `rm`, `clear`), process and IPC tools (`ps`, `threads`, `kill`, `suspend`, `resume`, `sleep`, `pipes`, `mqueues`, `mqsend`, `mqrecv`), identity and accounts (`whoami`, `adduser`, `passwd`), network and hardware diagnostics (`ping`, `traceroute`, `netstats`, `rxsnap`, `gpuinfo`, `hdainfo`), graphics/audio demos and many more. The [migration tracker](https://github.com/JavierRodriguez78/KOs-System/issues/407) remains open for its final `/bin` inventory and regression audit (#438). Shell-only operations such as `cd` and bare `yield` retain their shell semantics.
- The former `sshd` simulator is not shipped with new images. In protected mode, `sshd` reports that KOs does not implement an SSH server and opens no port. An old `/bin/sshd.elf` remains blocked.
- **`kcc-user`** is installed as `/bin/kcc-user.uelf`, a verified isolated C compiler with floating point, `long long` and the bundled 3D renderer. The graphical and text IDEs support protected C projects. The original `kcc` and standalone `ide.elf` remain legacy tools.
- **KCurses demo** is installed as `/bin/kcurses.uelf`; `kcurses_demo` and `kcursers_demo` are aliases for the same verified Ring 3 executable.
- **Interactive `top` and `help`** use the protected [kcurses panel ABI](kernel/docs/kcurses-ring3.md). `top` is read-only and shows the current UID's processes; `help` is installed as `/bin/help.uelf` and provides searchable command sheets with syntax, examples, requirements and actual launch state, without executing the examples.
- `hello` / `neofetch` displays the KOs logo and system information; `logo32` opens the logo in a graphical window.
- **Sessions:** `su` and `logout` use verified Ring 3 frontends in the authenticated text shell and the trusted session service. Passwords are entered through hidden prompts (never command arguments); account changes enforce the caller's authority. The desktop uses its existing login/logout UI ([user management](kernel/docs/user_management.md)). Demo credentials are not production authentication.

### Networking

- **Intel e1000 and IPv4:** ARP, DHCP/static configuration, ICMP, UDP and DNS; descriptor reuse, recovery, bounded traffic and local fixtures are covered by the [integration tests](kernel/docs/net-integration.md).
- **Real TCP over IPv4:** lwIP client and server, send/receive, retransmission, window handling, FIN/cancellation, reconnect, bounded backlog and memory. Dedicated builds exercise local and e1000 connections, typed asynchronous DNS, owned handles, per-process capabilities and cleanup. The normal image includes bounded diagnostic/browser roles; arbitrary applications do not get unrestricted sockets or public listening rights. [Network policies](kernel/docs/net-integration.md).
- **Diagnostics:** `ping` accepts hostnames or IPv4; `traceroute` shows ICMP/UDP hops with approximate country/ASN markers. `mac random` and `mac restore` change the guest session MAC only; DHCP changes acquire a fresh lease, and failure never announces a released or guessed lease. Real `ss` inventory is read-only in dedicated test images, not the normal image.
- **Portcheck** (`/bin/portcheck.uelf`, enabled by default) checks a single authorized on-link private or routed public IPv4 target. The default 32 TCP ports fit in one native window where space permits (up to 800×600 client pixels); text mode retains KCurses and `--text` prints lines. Open, refused and no-reply states are distinct; conventional service names and passive SSH-based OS hints are evidence, not proof. No active fingerprinting, arbitrary payloads, UDP or address ranges ([Portcheck](kernel/docs/portcheck.md)).
- **ipinfo** (`/bin/ipinfo.uelf`) reports DNS/network/domain registration using RDAP over TLS 1.3 with bounded WHOIS fallback, and the target's TLS certificate, issuer, validity, SAN/chain and negotiated suite (port 443). Native graphical window, text KCurses or `--text`; certificate verdicts distinguish invalid and unverified time. See [networking](kernel/docs/networking.md#ipinfo) and [TLS inspection](kernel/docs/ipinfo-tls.md). Public-host and invalid-certificate checks are documented; the exact #445 acceptance remains open.
- Generic images retain explicit trusted entropy policy; Docker opts into its controlled QEMU. DNS, TCP and app capabilities remain separate; no unrestricted network access is implied.

### Native browser (KOs Browser 0.1)

- Installed as `/bin/browser.uelf`; launch from the desktop or with `browser` in a graphical terminal. Opens maximized; the kernel verifies the exact installed Ring 3 image.
- Opens public HTTPS (TLS 1.3, Mozilla roots and restrictions), explicitly typed `http://` and built-in `kos:/` pages. Each page has an isolated renderer process with no direct file, network or window access. A trusted entropy source is required for HTTPS; without trusted UTC the status explicitly says **time not verified** when using the RTC window.
- HTML and basic CSS (embedded/inline styles), built-in PNG/JPEG, QuickJS with DOM, events, timers, microtasks and same-origin external scripts/`fetch()`. Scripts have a 2 s / 6 MiB budget and a failed renderer can be restarted with F5. The [release and compatibility matrix](kernel/docs/browser-mvp.md) includes measured resource limits and a public-site survey, not a promise of universal compatibility.
- No cookies, network form submission, linked style sheets, web images, flex/grid, modules, workers, TLS 1.2 fallback or full modern web app compatibility. See [architecture](kernel/docs/browser-architecture.md) and [offline guide](kernel/docs/browser-offline.md).

### Native adaptive CPU service

- The kernel samples load, ready tasks, frame time, available RAM, background work and quota. A classical rule and a 6–8–5 neural model (101 parameters) propose background CPU quota changes. The default is **learn** (rule in charge with bounded exploration); `cpuadapt observe` stops changes and restores the quota to 100%. The learned model does not directly act while learning.
- Local experience recording, training, versioned weights, rollback and shadow evaluation are implemented. The model can take over the background quota only under its constrained evaluation/authorization policy. FP32 [model files](kernel/docs/cpu_model_file.md) also support up to 8 weight layers and 1,048,576 parameters. [Ten model sizes](kernel/docs/cpu_training.md#larger-models) were compared; the original small model did not demonstrate a statistically reliable advantage over the rule.
- The [GPU/CPU inference selector](kernel/docs/cpu_adaptive.md#gpu-or-cpu) can run compatible model files through virtual VirtIO-GPU/VirGL or on the CPU, checking scores against CPU and respecting budgets, contention and failure. This is not a native GPU driver or LLM; a proposed 24-hidden-neuron/multidomain supervisor remains in [#513](https://github.com/JavierRodriguez78/KOs-System/issues/513).
- Inspect `cpuadapt`, `cpuadapt log`, `cpuadapt train`, `cpuadapt shadow`, `cpumodel test`, `cpustat sched` and `gpucompute`. See [adaptive service](kernel/docs/cpu_adaptive.md), [training in KOs](kernel/docs/cpu_learn.md), [weights](kernel/docs/cpu_weights.md) and [shadow evaluation](kernel/docs/cpu_shadow.md).

## Quick start with Docker

The fastest way to try KOs needs nothing but Docker. The image compiles the OS from source and runs it in QEMU; you see the screen in your browser.

```bash
make docker-build    # build the image (compiles the ISO and the data disk)
make docker-run      # boot KOs in the background
```

After about 40 seconds open **<http://localhost:6080/vnc.html?autoconnect=1&resize=scale>** and log in as `root` / `root`. Any VNC client on `localhost:5900` works too.

Sound plays through the host's PulseAudio when there is one: WSLg on Windows, PulseAudio or PipeWire on Linux (`AUDIO=auto`, see the options below). Try `playwav /usr/share/sounds/startup.wav` in a KOs terminal.

### Make targets

| Target | Description |
|---|---|
| `make docker-build` | Build the `kos-system` image. Stage 1 compiles the kernel, the apps, the ISO and `disk.img`; stage 2 only contains QEMU and noVNC. |
| `make docker-run` | Start the `kos` container in the background and print the URL. |
| `make docker-logs` | Follow the kernel serial console. |
| `make docker-stop` | Stop the container. |
| `make docker-restart` | Stop and start again. |
| `make docker-reset` | Delete the persistent data volume (see `PERSIST`). |
| `make docker-help` | Show the built-in help. |

### Options

Pass them on the command line, for example `make docker-run VGA=std MEM=1024`.

| Variable | Default | Description |
|---|---|---|
| `VGA` | `auto` | Graphics card: `virtio` (the virtio-gpu draws the desktop; 3D windows are shown without a copy), `vmware` (VMware SVGA backend, hardware cursor) or `std` (plain VGA, CPU compositor). `auto` is `virtio` when there is 3D (`GPU`), else `vmware`. |
| `GPU` | `auto` | 3D: a virtio-gpu with VirGL, drawn by the host's GPU. `d3d12` uses the Windows GPU from WSL (`/dev/dxg`), `dri` a Linux GPU with a Mesa driver (`/dev/dri`), `soft` the host's CPU (to compare), `off` none. `auto` takes `d3d12` or `dri` if the host has it, else `off`, and boots without 3D if it does not work. Type `gpuinfo` (it names the renderer), `gputri`, `gpuscene` or `cube3d` in the KOs shell. |
| `MEM` | `512` | Guest RAM in MB. |
| `CPUS` | `4` | Processors for the guest (1 to 16). |
| `NET` | `tap` | Routed NAT with `NET_ADMIN` and `/dev/net/tun` for traceroute hop visibility. Use `NET=user` for QEMU user-mode NAT. Docker Desktop may hide hops beyond its VM; missing replies remain timeouts. |
| `PERSIST` | `0` | `1` keeps the data disk in the Docker volume `kos-data`, so files survive restarts. With `0` every run starts from a clean disk. |
| `KVM` | `0` | `1` passes `/dev/kvm` to QEMU. Experimental. An e1000 boot hang was reported under KVM; TCG is the default. See the [validation matrix](kernel/docs/e1000-platform-validation.md). |
| `AUDIO` | `auto` | The guest has an Intel HD Audio card, so programs such as `audiodemo` find a device. `pa` plays its sound through the host's PulseAudio: WSLg on Windows (`/mnt/wslg/PulseServer`), or PulseAudio/PipeWire on Linux (`$XDG_RUNTIME_DIR/pulse/native`). The socket is mounted in the container, since noVNC carries no sound. `auto` picks `pa` when one of those sockets exists, else `none`, which discards the sound. `wav` writes it to `output/kos-audio.wav` (complete after `make docker-stop`); `off` removes the card. Set `PULSE_SOCKET=/path` for another socket. |
| `AUDIO_TEST` | (empty) | `<hz>:<ms>`, for example `440:1000`: KOs plays that tone once at boot (for checking the WAV). |
| `NOVNC_PORT` | `6080` | Host port for the browser client. |
| `VNC_PORT` | `5900` | Host port for VNC clients. |
| `IMAGE` / `CONTAINER` | `kos-system` / `kos` | Image and container names. |

> [!NOTE]
> Ports are published on `127.0.0.1` only because the VNC server has no password. The keyboard layout inside KOs is Spanish by default; the taskbar's keyboard button switches it to US ([keyboard](kernel/docs/keyboard.md)).

The Docker files live in [`docker/`](docker): the multi-stage [`Dockerfile`](docker/Dockerfile) and the [`entrypoint.sh`](docker/entrypoint.sh) that launches QEMU. Inside the container the entrypoint also honours `KOS_VGA`, `KOS_GPU`, `KOS_MEM` and `KOS_ACCEL`.

## Building from source

### Prerequisites

A Linux host (or WSL2) with a compiler able to produce 32-bit code, CMake 3.16+, GRUB tools and QEMU. On Debian/Ubuntu:

```bash
sudo apt update
sudo apt install -y build-essential gcc-multilib g++-multilib cmake \
    grub-pc-bin grub-common xorriso mtools dosfstools \
    qemu-system-x86 gdb
```

### Build

```bash
git clone https://github.com/JavierRodriguez78/KOs-System.git
cd KOs-System

cmake -S . -B build
cmake --build build --target iso diskimg -j"$(nproc)"
```

This produces:

| Artifact | Location |
|---|---|
| Kernel binary | `build/mykernel.bin` |
| Bootable ISO | `build/mykernel.iso` (also copied to `output/`) |
| Userland programs | Verified `/bin/*.uelf` in the FAT32 seed; `disk/bin/*.elf` are legacy build artifacts (protected dispatch does not load them arbitrarily). |
| FAT32 template with apps, startup configuration and examples | `build/images/kos-seed.img` |

### Build targets

| Target | Description |
|---|---|
| `all` (default) | Kernel binary and all userland apps. |
| `apps` | Only the `/bin/*.elf` programs. |
| `iso` | GRUB bootable ISO. |
| `diskimg` | Build the 128 MiB FAT32 template in `build/images/`, leaving `disk.img` alone. |
| `disk-local` | Initialize a new working `disk.img` from the template only if absent. |
| `diskimg-vfat-fixture` | Build an isolated FAT32 image with 8.3 and VFAT test resources. |
| `vfat-image-test` | Boot the isolated image and verify that an existing FAT16 disk stays unchanged. |
| `vdi` | Convert the clean template to `build/images/kos-seed.vdi`; never converts the working disk. |
| `docs` | Doxygen API documentation (needs `doxygen` and `graphviz`). |
| `audio_tests` | Host tests of the audio service behind `<kos/audio.h>` (streams, queues, drain/stop, process exit, mixing, volume, 44.1/48 kHz conversion) with ASan/UBSan. |
| `wav_tests` | Host tests of the WAV parser of `playwav` (valid, truncated, inconsistent and damaged files) with ASan/UBSan. |
| `ogg_tests` | Host tests of the Ogg Vorbis decoder of `playogg` (exact decoding against stb_vorbis, cut and damaged files, x87 math) with ASan/UBSan. |
| `hda_tests` | Host tests of the HD Audio driver (reset, codecs, output route, DMA stream) with ASan/UBSan. |
| `virtio_tests` | Host tests of the virtio-gpu driver (VirtIO PCI transport and virtqueues, VirGL contexts, resources, drawing, depth and textures, gfx3d on it, and the desktop it puts together), against a simulated device, with ASan/UBSan. |
| `audio-test` | Boots the ISO headless with Intel HDA writing to a WAV, has KOs play a 440 Hz tone and checks its frequency and duration ([`tools/audio_test.py`](tools/audio_test.py)). |
| `vfat-roundtrip-test` | Boots KOs on VFAT test disks and checks long names in kcc, the shells, the file browser and Faro's project, edits included, across reboots (needs `-DKOS_VFAT_READ_TEST=ON`, see [VFAT](kernel/docs/vfat.md)). |
| `context-menu-test` | Unit test of `<kos/context_menu.h>`, then right-clicks in QEMU on a throwaway disk. |
| `ide-project-wizard-test` | Drives the desktop IDE's New Project wizard in QEMU: cancel, name collision, persistence and running from the context menu. |
| `text-ide-project-test` | The same for the text-mode `ide`, typing on the keyboard in QEMU. |
| `ring3-paging-test` / `ring3-tss-test` | Check the user page directories and the per-CPU TSS with 1 and 4 CPUs (need `-DKOS_RING3_PAGING_TEST=ON` / `-DKOS_RING3_TSS_TEST=ON`, see [Ring 3](kernel/docs/ring3.md)). |
| `telemetry_tests` / `cpu-telemetry-test` | Host tests of the CPU telemetry's samples and of the CPU model against its Python reference; in QEMU, the telemetry at rest and under a background load, and the model's self-check ([CPU telemetry](kernel/docs/cpu_telemetry.md), [CPU model](kernel/docs/cpu_model.md)). `cpu-model-file-test` loads model files of several sizes, and damaged ones, from the disk in QEMU ([model files](kernel/docs/cpu_model_file.md)). `cpu-quota-test` checks the background CPU quota's rules, limit and lapse in QEMU ([CPU quota](kernel/docs/cpu_quota.md)), `cpu-adaptive-test` that the adaptive service only observes when told to ([adaptive service](kernel/docs/cpu_adaptive.md)), `cpu-learn-test` that it learns by default, the rule in charge with tries of its own ([learning signal](kernel/docs/cpu_learning_signal.md)), `cpu-learn-train-test` that KOs trains the model itself from its experiences ([training in KOs](kernel/docs/cpu_learn.md)), `cpu-weights-test` that the learned weights are kept on disk, loaded at boot and can go back ([learned weights](kernel/docs/cpu_weights.md)), `cpu-shadow-test` that the model takes the quota only through the shadow evaluation and gives it back ([shadow evaluation](kernel/docs/cpu_shadow.md)), `cpu-dock-test` that the NeuralNet tile shows every mode and every figure of the learning, read back from screenshots ([on the desktop](kernel/docs/cpu_adaptive.md#on-the-desktop)), `cpu-experience-test` that its experiences are kept on disk across boots, power cuts and damaged records ([experiences](kernel/docs/cpu_experience.md)), and `cpu-soak` the whole learning series for hours of use on one disk, with power cuts and reboots ([long real use](kernel/docs/cpu_soak.md)). |
| `ring3-policy-test`, `ring3-process-test`, `ring3-syscall-test`, `ring3-media-test`, ... | The checks of the **Ring 3** CI workflow (`.github/workflows/ring3.yml`): the launch policy, CPL3, memory permissions, faults, reaping, the ABI, windows and sound, with 1 and 4 CPUs ([Ring 3](kernel/docs/ring3.md#comprobación)). |
| `ring3-help-test`, `ring3-kcurses-top-test` | Protected interactive help, kcurses and top, including text and graphical consoles. |
| `ring3-browser-offline-test` | Offline browser UI on disposable protected VMs (no NIC, 1/4 vCPU). |
| `ring3-browser-budget-test` | KOs Browser's memory, idle CPU and stop-latency budgets, per document ([browser-maintenance.md](kernel/docs/browser-maintenance.md)). |
| `time_tests` | Calendar and time-zone/DST boundary tests. |
| `gpu-cpu-choice-test` | Adaptive model CPU/GPU selection; GPU results depend on the host backend. |
| `gfx3d_tests` | Builds and runs the host tests of the 3D renderer (rasterizer, pipeline, depth, textures, backend choice) with ASan/UBSan, after checking that the i386 library needs no libgcc. |
| `ceniza_tests` | Host tests of the game Ceniza with ASan/UBSan: maps, collisions, monsters and weapons, the textures, the light and shadows, whole frames drawn with libgfx3d, and the sound mixer. |

### Network integration checks

The offline suite is also a Make target:

```bash
make net-integration-test
NET_GROUP=web-app JOBS=4 make net-integration-test
```

It needs a Linux host with Python 3, QEMU, iproute2 and util-linux, and
isolates reference peers in a network namespace with only loopback active.
The [13-group matrix](kernel/docs/net-integration.md#recorded-evidence-2026-12-22)
passed 59/59 required stages on main at `47f9693` and the PR #398 merge ref; the original incomplete
CI run and the successful retry are recorded. KVM and physical e1000
results are tracked separately in [#236](https://github.com/JavierRodriguez78/KOs-System/issues/236).
The normal Docker/QEMU image does not enable these test fixtures; it includes only its bounded production browser and diagnostic roles.

### CI validation and troubleshooting

See the [CI rollout validation](kernel/docs/ci-rollout.md) for measured
runner/latency costs, the retained Ring 3/NET coverage, reproducible
full and documentation-only checks, selective retries and safe rollback.
The final performance acceptance is tracked in [#466](https://github.com/JavierRodriguez78/KOs-System/issues/466).

## Running in QEMU

The normal QEMU targets create `disk.img` on first run. Later builds,
including `clean`, do not regenerate or convert that working disk. For a
throwaway boot or instructions for copying resources offline, see
[the VFAT image guide](kernel/docs/vfat.md#imágenes-de-compilación-y-discos-persistentes).

```bash
cmake --build build --target qemu-gtk
```

| Target | Display | Notes |
|---|---|---|
| `qemu-gtk` | GTK window, scalable | **Recommended.** VMware SVGA backend; serial log in `build/serial.log`. |
| `qemu-gtk-view` | GTK window, zoom to fit | Like `qemu-gtk`, and follows the serial log in the terminal. |
| `qemu-gtk-std` | GTK window | Plain VGA card, to compare against the GPU backend. |
| `qemu` | GTK window | VMware SVGA with the serial console on the terminal. |
| `qemu-usb` | GTK window | Enables USB keyboard and mouse. |
| `qemu-log` | GTK window | Snapshot mode with verbose guest-error logging. |
| `qemu-ro` | SDL window | Snapshot mode: the disk image is never modified. |
| `qemu-vvfat` | SDL window | Maps the host `disk/` folder as the FAT drive. |
| `qemu-inbound-test` | Headless | Forwards host port 5555 (TCP/UDP) for network tests. |
| `debug` / `gdb` | SDL window | Start halted with a GDB stub; `gdb` also attaches GDB. |

QEMU gets 4 CPUs by default; change it with `cmake -S . -B build -DKOS_CPUS=8` (1 to 16).

Audio is off by default. `-DKOS_AUDIO=pa` (or `pipewire`, `alsa`, `sdl`) adds an Intel HD Audio card played through that host backend; `-DKOS_AUDIO=wav` writes its output to `build/kos-audio.wav` instead. See [Sound](#sound-1) for what to play, and [`kernel/docs/audio_hda.md`](kernel/docs/audio_hda.md).

The default **graphic mode**, **graphic mode (debug)** and **text mode** entries boot protected. Separate **LEGACY** entries are for trusted old programs.

## Using KOs

### Reviewing shell output

Press **Page Up** or **Page Down** at the shell prompt to move through
earlier output. Typing again returns you to the live prompt. These keys
review terminal output, not previous commands. A running terminal
application still receives its own page keys. In a graphical shell,
move the pointer near the right edge to reveal the scrollbar. Drag
the thumb or click the track to move through history. The bar hides
when you move away, unless you are still dragging it.

The text console keeps up to 256 additional rows; graphical terminals
keep up to seven previous screens each. Output that arrives during
review does not jump to the prompt, although old rows are evicted as
buffers fill. Clearing the terminal also clears its output history.


### Accounts

| User | Password | Notes |
|---|---|---|
| `root` | `root` | Superuser |
| `user` | `user` | Regular account |

On the login screen the first user is chosen and the password field has the focus: type the password and press <kbd>Enter</kbd>. <kbd>Up</kbd>/<kbd>Down</kbd> (or a click on the name) choose another user, and <kbd>Tab</kbd> moves between the user and the password. In text mode the console asks for the user name, then the password.

### Desktop

- The taskbar lists open windows; click one to focus, minimize or restore it.
- <kbd>+</kbd> opens a new terminal, <kbd>A</kbd> opens the application launcher and <kbd>R</kbd> opens the power menu (root only, with confirmation).
- The launcher shows each application's icon and has a search field: type to filter, then a click or <kbd>Enter</kbd> opens an entry; <kbd>Esc</kbd> clears the search, then closes it. Its bottom row has Log out, Restart and Shut down. Entries come from `/usr/share/desktop/*.desktop` ([desktop apps](kernel/docs/desktop_apps.md)).
- Drag desktop icons to arrange them; right-click the empty desktop to sort by name or type, or open Terminal, Files, IDE and Applications.
- In the file browser, double-click folders (including `..`), source files/projects or recognized isolated programs; right-click for the context menu. Use Back/Forward/Up/Home/Refresh or the wheel to navigate. Deletion asks for explicit confirmation.
- Open **Date and Time** for the calendar, clock and time-zone selection.
- The terminal starts minimized: click **Shell** in the taskbar.
- In a graphical terminal, click **+** to open a tab, a tab to switch, or **x** to close it. Up to four tabs share a window but each keeps its own shell thread, directory, input, and scrollback. Only the background is translucent. The text console is unchanged.
- Every terminal runs its own programs: start `top` in one and keep working in another. Keys go only to the program of the terminal you type in.
- The **Process Monitor** shows every thread with its CPU, core, time, stack and disk I/O; select one to end, stop, resume it or change its priority.
- To observe scheduling, boot with 4 vCPU and try `cpuload 4 10 fg`, then `cpustat sched`. Process Monitor shows the per-core activity; ordinary protected applications are still pinned to CPU 0 (the [#320 measurements](kernel/docs/smp.md#measuring-how-work-spreads) quantify this).

### Shell

Type `help` for the interactive catalog. Use arrows to select a command,
Enter for its details, `/` to filter, and Q/F10 to leave. Use `help top`
for a text sheet or `help --list` for the plain list. For process
monitoring, `top` opens the htop-style panel; `top -n 2` prints in batch mode.
`hello` shows the system overview. A few examples:

```text
root@kos:/# ls bin
root@kos:/# echo hello from kos
root@kos:/# free          # memory usage
root@kos:/# ps            # scheduler view: running, ready and sleeping tasks
root@kos:/# threads       # every thread with its state and priority
```

The [BIN migration audit](kernel/docs/bin-audit.md) classifies all 55 original names and 37 historical apps, and checks exact ELF32/i386 seed bytes against immutable kernel images. The default profile installs 51 protected utilities; aliases share their canonical image, while shell operations stay in the shell. Explicit LEGACY mode is separate. CI and the Docker build audit the seed; the QEMU catalog regression covers text and GUI on 1/4 vCPU. A persistent disk must be updated offline from the matching trusted seed without overwriting user data.

In protected mode, run migrated commands by name and your own isolated programs with `run-kcc-user` (installed as `/bin/run-kcc-user.uelf`). The demo `runuser` is installed as `/bin/runuser.uelf`. An unrecognized command does not fall back to an old `/bin/*.elf`. Legacy app packaging and development are documented in the [KCC guide](kernel/docs/kcc.md).

### Network diagnostics

Try `ifconfig`, `mac status`, `ping -c 2 www.google.es` or
`traceroute -m 8 www.google.es` inside a networked QEMU guest. Both network
commands also accept a literal IPv4 address. The graphical **Route map**
shows measured hops and RTT; public hop lookups use country/ASN registration
via DNS, so markers are approximate country points, not router locations.
Private hops and timeouts remain in the table. Use `--no-geo` to disable
those extra queries, or `-U` for UDP probes. Docker's default TAP forwarding
can expose actual hops on Linux; Docker Desktop NAT may hide them.
`mac random` and `mac restore` are root-only session changes, not changes
to the physical host's adapter or public IP. The widget shows active
and original addresses separately.

The normal image includes Portcheck and ipinfo. For example, on a host
you own or have permission to diagnose:

```text
portcheck 192.168.1.10 22,80,443
ipinfo --text example.org
gpuinfo
cpustat sched
```

Omit Portcheck's port list to inspect its 32 defaults. With a native graphical
desktop, both network diagnostics open their own windows; in text mode they
use KCurses. A timeout is not proof that a port is closed, and an OS hint
is not an identification guarantee.

Protected `ss` has real TCP inventory in dedicated opt-in test profiles,
not in the normal image. See [networking](kernel/docs/networking.md),
[ss inventory](kernel/docs/tcp-ss-inventory.md) and the [offline matrix](kernel/docs/net-integration.md).

### Browser and adaptive service

Open **KOs Browser** from the launcher or run `browser` in a graphical
terminal. Try `kos:/media`, Ctrl+L for the address, Alt+Left/Right for
history, F5 to reload and F6 to change the internal viewport width.
The browser also opens public HTTPS when booted with trusted entropy, and explicitly typed `http://` pages. Try `kos:/guide` for controls or `kos:/javascript` for the offline script demo; see [supported features](kernel/docs/browser-mvp.md).

The adaptive service starts in learning mode (rule in charge). Use
`cpuadapt`, `cpuadapt log`, `cpuadapt train` and `cpuadapt shadow` for its
state and learning. `cpumodel test` checks reference vectors, and
`cpumodel file /PATH` inspects a model. `cpuadapt model file /PATH`
loads a model for observation; `cpuadapt run auto`, `cpuadapt run cpu`
or `cpuadapt run gpu` select inference placement. `cpuadapt observe`
resets the background quota to 100%. See the [adaptive service guide](kernel/docs/cpu_adaptive.md).

### Writing C programs inside KOs

In protected mode, start with the bundled hello example. Here, `0` is the
UID of the demo root account; use your own UID for the output directory.
The shell shows your private home as `~` (`cd ~` returns there); the
file browser displays the name of the account instead of the numeric UID.
The real on-disk path remains `/home/users/UID`.

```text
cd /home/examples
kcc-user --project -o /home/users/0/hola.uelf ./hola.c
run-kcc-user /home/users/0/hola.uelf
```

Open the graphical **IDE** from the launcher and choose **New** to create
a project with `project.kcc` and `main.c` in your private home. Existing
`.kcc` projects show their file tree alongside the editor.
**F5** compiles, **F8** jumps to a diagnostic, and **F9** builds and runs
the program. To try a complete example, open `/home/examples/faro.kcc`
and press **F9**.

In the protected text console, open `ide` and use **F4** to create a
project in your private home. **F5**, **F8** and **F9** perform the same
build, diagnostic and run actions. The text frontend is a trusted part
of KOs; the compiler and the resulting `.uelf` run in Ring 3.
See [KCC and the IDE](kernel/docs/kcc.md).

### Graphical programs

Programs built with the project's toolchain can open windows through `<kos/gfx.h>` ([graphics API](kernel/docs/gfx_api.md)). On the desktop, run the demo from a terminal:

```text
root@kos:/# gfxdemo          # one 320x200 window
root@kos:/# gfxdemo 2        # two windows, to try focus changes
```

Hold an arrow key to move the square of the focused window; <kbd>Esc</kbd> or the close button closes a window. In text mode the demo says it needs the graphical desktop.

`cube3d` draws a textured cube with the [3D renderer](kernel/docs/gfx3d.md): arrows turn it, space stops it, `c` and `d` switch culling and the depth buffer, <kbd>Esc</kbd> quits; it prints which renderer draws and its frame rate (`cube3d 320 240` in protected mode, `--software` or `--hardware` to force the renderer; `--copy` uses CPU in protected auto mode, while the explicit legacy demo can read back after each draw).

**Ceniza** is an original first-person shooter and an example program for `kcc`: a descent into a burnt-out foundry with two kinds of animated monsters built from many shapes, a pistol and a shotgun held in hand, lamps that light the rooms and cast soft shadows, a muzzle flash that lights the walls, synthesized sound effects placed in the world and generated music. Open `/home/examples/ceniza/ceniza.kcc` in the IDE and press <kbd>F9</kbd>: `kcc-user` compiles it with the 3D renderer from source and runs it isolated in Ring 3, in the default (protected) mode. WASD or the arrows move, Shift runs, Ctrl, Space or a left click fires, dragging with the right button looks around, <kbd>1</kbd>/<kbd>2</kbd> switch weapons, <kbd>M</kbd> mutes the music. It draws at 320x240 with the GPU when there is one (`make docker-run`), else with the CPU (`--software` and `--hardware` choose); `-m map.txt` plays your own text map. It needs `-DKOS_AUDIO=pa` (or another backend) for sound in QEMU. See [Ceniza](kernel/docs/ceniza.md).

**Faro de Bruma** is an original 2D platform game for the graphical desktop.
Open `/home/examples/faro.kcc` in the desktop IDE in protected mode. F5 builds
`faro.uelf` in your private home; F9 builds and runs it in Ring 3, with the
project directory as the working directory. From a graphical terminal (example
UID 0; replace `/home/users/0` with your own private directory):

    cd /home/examples
    kcc-user --project -o /home/users/0/faro.uelf ./faro.c
    run-kcc-user /home/users/0/faro.uelf

Keep `faro-src/` and `faro-art.bmp` alongside the project and run it from
that directory. The old Ring 0 executable is not used. The game loads the atlas
from its working directory and reports an error if it is missing or invalid;
it does not take textures from a different project. To recreate the original
pixel art, run `python3 tools/draw_faro_atlas.py` on the host.

Press Enter to skip the opening or choose **Jugar** in the menu. Use Left/Right to move, Space or Up to jump, R to restart and Esc to return to the menu. Choose **Salir** or press Esc in the menu to close the game. Collect six optional crystals, jump on the patrols and reach the lighthouse. It uses `<kos/gfx.h>` without GPU acceleration or audio.

Programs compiled in KOs with `kcc` can use the same API and the [CPU 3D renderer](kernel/docs/gfx3d.md) (`<kos/gfx3d.h>`). Two examples are in `/home/examples`: open `ventana.c` (2D) or `cubo.c` (a textured spinning cube) with `ide` and press <kbd>F9</kbd>.

### Sound

With a sound card (Docker has one by default; with CMake, configure with `-DKOS_AUDIO=pa`):

```text
root@kos:/# playwav /usr/share/sounds/startup.wav     # the startup chime
root@kos:/# playwav -i song.wav                       # only check a file and show its format
root@kos:/# playogg /usr/share/sounds/faro.ogg        # an Ogg Vorbis song
root@kos:/# player                                    # the Music Player window (also in the A menu)
root@kos:/# audiodemo play 440 2000                   # a 440 Hz tone for 2 s
```

`playwav` plays 16-bit PCM WAV, mono or stereo, at 44.1 or 48 kHz; Esc or `q` stops it. It reads the file in blocks, so long files take no more memory than short ones. Several programs can play at once: the service mixes them. `playogg` plays Ogg Vorbis at the same rates and channels. [`tools/make_wav.py`](tools/make_wav.py) and [`tools/make_ogg.py`](tools/make_ogg.py) make test files (tones, the startup chime, a test tune, broken files) on the host; copy them to the disk image with `mcopy`. See the [WAV player](kernel/docs/playwav.md), the [Ogg Vorbis player](kernel/docs/playogg.md) and the [audio API](kernel/docs/audio_api.md) to play sound from your own programs.

In protected mode, run `audiodemo`, `playwav` and `playogg` by command
name, not as old `/bin/*.elf` files. They run in Ring 3, using owned PCM
streams; the WAV and Ogg decoders run in the player, not the kernel. Read files
from your private home, `/home/examples` or the read-only
`/usr/share/sounds` directory. Esc or Q cancels foreground playback.
`playwav -i` and `playogg -i/-t` also work without a sound card; the
protected Ogg test reports elapsed time, not process CPU time.
`audiodemo` plays a default tone (or `audiodemo play HZ MS`). Its old
hardware and mixer diagnostics remain legacy-only. `hdatone` and `hdainfo`
are verified Ring 3 commands in both shells, with scoped access.
`netstats` and `rxsnap` use verified Ring 3 executables to expose only
cached e1000 software counters; the old raw `rxsnap` command is confined
to LEGACY. Root does not bypass the protected-mode boundary.
Use `audiodemo play 440 2000`, `lshw` and `ifconfig` for protected playback
and inventory. The Music Player opens from **A → Music Player** in protected
mode, or with `player [FILE...]` in a graphical terminal. It uses isolated
windows and audio streams and lists only authorized media directories.

Further reading: [programs and their memory](kernel/docs/processes.md), [multiprocessor support](kernel/docs/smp.md), [desktop apps](kernel/docs/desktop_apps.md), [kcc and the IDE](kernel/docs/kcc.md), [graphics API](kernel/docs/gfx_api.md), [3D renderer](kernel/docs/gfx3d.md), [Ceniza](kernel/docs/ceniza.md), [virtio-gpu](kernel/docs/virtio_gpu.md), [audio API](kernel/docs/audio_api.md), [HD Audio driver](kernel/docs/audio_hda.md), [WAV player](kernel/docs/playwav.md), [Ogg Vorbis player](kernel/docs/playogg.md), [Music Player](kernel/docs/player.md), [VFAT long names](kernel/docs/vfat.md), [Ring 3 contract](kernel/docs/ring3.md), [networking](kernel/docs/networking.md), [user management](kernel/docs/user_management.md), [boot stages](kernel/docs/boot_stages.md), [CPU telemetry](kernel/docs/cpu_telemetry.md), [the CPU model](kernel/docs/cpu_model.md), [its model files](kernel/docs/cpu_model_file.md), [the background CPU quota](kernel/docs/cpu_quota.md) and [the adaptive CPU service](kernel/docs/cpu_adaptive.md).

## Debugging

- **Serial console:** kernel logs go to COM1. `qemu-gtk` writes them to `build/serial.log`; `qemu` and `make docker-logs` show them live.
- **GDB:** `cmake --build build --target gdb` boots QEMU halted and attaches GDB using `kernel/.gdbinit`.
- **Input diagnostics:** verbose keyboard, mouse and IRQ logging is behind a build flag:

```bash
cmake -S . -B build -DKOS_INPUT_DEBUG=ON     # or OFF (default)
cmake --build build --target iso -j"$(nproc)"

# or with presets
cmake --preset debug-input-on
cmake --build --preset debug-input-on-iso
```

- **Boot option `gpu=off`:** disables the VMware SVGA backend and falls back to the CPU compositor.

## Project layout

```text
KOs-System/
├── Makefile                 Docker helpers (make docker-*)
├── CMakeLists.txt           Top-level CMake entry point
├── docker/                  Dockerfile and QEMU entrypoint
├── disk/                    Sources for the FAT32 image template (/bin, /etc, /home, /usr/share)
├── tools/                   Host scripts: QEMU tests (audio, VFAT, context menus, IDE projects, Ring 3), WAV/Ogg makers, Faro's art (tools/README.md)
├── docs/media/              Logo and screenshots
└── kernel/
    ├── arch/x86/            Boot files, GDT, interrupts, PIC, RTC, SMP (local APIC, AP start-up)
    ├── application/         Userland programs built as /bin/*.elf (including kcc and ide)
    ├── docs/                Design notes (processes, SMP, kcc, graphics, 3D, networking...)
    ├── cmake/               Build definition (targets, apps, ISO, QEMU)
    ├── include/             Kernel headers (kos/gfx.h, gfx3d.h, gpu.h, audio.h, context_menu.h: the APIs for programs)
    ├── libgfx3d/            CPU 3D renderer, linked into programs (and into the kernel for kcc programs)
    ├── tests/               Host tests: 3D renderer, virtio-gpu, audio service, HD Audio driver, WAV/Ogg, kcc projects, Faro
    └── src/
        ├── audio/           Audio service: streams, mixer, volume, rate conversion
        ├── console/         TTY, logger, shells
        ├── drivers/         Keyboard, mouse, ATA, GPU, HD Audio, network, USB, VGA
        ├── fs/              FAT16 / FAT32 with VFAT long names
        ├── graphics/        Framebuffer, compositor, terminal
        ├── memory/          PMM, paging and per-program address spaces, heap
        ├── net/             Ethernet, ARP, IPv4, ICMP, UDP, DNS, bounded TCP and egress policy
        ├── process/         Multi-CPU scheduler, threads, sync, pipes, message queues
        ├── services/        Service manager, window manager, users, network
        └── ui/              Widgets, login screen, launcher, IDE, process monitor, program windows
```

## Continuous integration

The [Ring 3 workflow](.github/workflows/ring3.yml) uses ten 1/4-vCPU
shards (five per CPU configuration), verified reusable image artifacts,
dependency and compiler caches, longer jobs scheduled first and
independent LAN checks. Source changes retain full runtime and coverage
gates, including NET 59/59, HTTP, TLS and renderer regressions/budgets;
only unambiguous documentation-only changes qualify for the lighter
path. Nightly regression and rollout reporting are implemented.
Performance validation is still in progress: [CI rollout evidence](kernel/docs/ci-rollout.md)
distinguishes actual wall time, queue delay, runner minutes, source tree,
runner version and cold/warm cache state. [#466](https://github.com/JavierRodriguez78/KOs-System/issues/466)
remains open until the controlled comparisons and validation are complete.

The [x86-64 matrix](.github/workflows/arch-x86_64.yml) is a required suite too. It
compiles the x86-64 profile and boots it under SeaBIOS and OVMF with 1, 2
and 4 vCPUs. It checks boot, Ring 3, drivers, the desktop and the
reference programs as separate cells. The coverage job joins it with the
i386 shard receipts into one [architecture matrix](kernel/docs/arch-matrix.md).

## Roadmap

- [x] Multiboot 1/2 boot through GRUB
- [x] GDT, IDT, interrupts and exceptions
- [x] Physical memory manager, paging and kernel heap
- [x] PS/2 keyboard and mouse, VMware absolute pointer
- [x] PCI, ATA and FAT32
- [x] VESA framebuffer and VMware SVGA backend
- [x] Preemptive multitasking
- [x] Graphical desktop with login, windows and shell
- [x] ELF loader and userland programs
- [x] SMP support
- [x] Per-program address spaces and programs running side by side
- [x] Per-thread x87 FPU state
- [x] Concurrent execution across CPUs (subject to affinity and scheduling policy)
- [x] C compiler (kcc) and IDE inside KOs
- [x] Graphics API for programs: windows, frames and events
- [x] CPU 3D renderer with depth buffer and textures
- [x] Sound: Intel HD Audio driver, audio API with mixing, volume and 44.1/48 kHz conversion
- [x] WAV playback from the disk (`playwav`), sound in Docker through the host's PulseAudio
- [x] Ogg Vorbis playback (`playogg`)
- [x] Music Player window, and mouse events for program windows
- [x] VFAT long file names in the filesystem, shells, file browser and kcc
- [x] virtio-gpu with VirGL: virtual 3D through the host renderer (GPU-backed or software), also in Docker, and desktop composition on the virtual device
- [x] Right-click context menus, file actions in the file browser
- [x] Projects in the IDE (`.kcc` manifests, project tree, New Project wizard)
- [x] A first-person shooter (`ceniza`) on gfx3d and the audio API, compiled by `kcc-user` and run in Ring 3
- [ ] Relative mouse (pointer capture) for programs, and distance fog in gfx3d
- [ ] Sound on real hardware (#40); blocked until a machine is available, see [what stops it](kernel/docs/audio_hda.md#real-hardware-39-40)
- [x] User mode (Ring 3) and memory protection between kernel and programs, on by default and checked in CI with 1 and 4 CPUs; the remaining Ring 0 programs are listed in [the migration plan](kernel/docs/ring3-app-migration.md)
- [x] Complete e1000 TX/RX and a TCP stack for IPv4 (offline QEMU TCG, 1/4 vCPU; [integration matrix and evidence](kernel/docs/net-integration.md#recorded-evidence-2026-12-22)). Bounded normal-image browser/diagnostic access is not unrestricted Internet access. [KVM and physical e1000 validation](kernel/docs/e1000-platform-validation.md) remain pending (#236).
- [x] Desktop navigation, double-click isolated app launch, wheel input, movable icons and automatic time-zone detection
- [x] Ring 3 kcurses, htop-style top and interactive command help
- [x] Native CPU model observation, local experience/training and shadow evaluation, variable model files, and virtual GPU/CPU inference selection
- [ ] KVM and physical e1000 validation ([#236](https://github.com/JavierRodriguez78/KOs-System/issues/236)); the NET tracker [#229](https://github.com/JavierRodriguez78/KOs-System/issues/229) stays open for this work
- [x] Native i386 browser: KOs Browser 0.1 reads HTTPS pages with embedded styles and scripts in an isolated renderer ([release and compatibility](kernel/docs/browser-mvp.md), [architecture](kernel/docs/browser-architecture.md), [#151](https://github.com/JavierRodriguez78/KOs-System/issues/151))
- [x] Native x86-64 kernel: BIOS and UEFI boot, ELF64 Ring 3, SMP, base drivers, a first desktop and the base programs, in QEMU (separate from the i386 build; [#378](https://github.com/JavierRodriguez78/KOs-System/issues/378), [matrix](kernel/docs/arch-matrix.md))
- [ ] x86-64: the i386 desktop, network, audio and an x86-64 KCC backend; physical hardware
- [x] Read-only GPU PCI inventory and host-tested bounded MMIO planning ([#556](https://github.com/JavierRodriguez78/KOs-System/pull/556); physical mapping validation remains open in #300)
- [ ] Native AMD/NVIDIA GPU drivers ([#299](https://github.com/JavierRodriguez78/KOs-System/issues/299)); no physical model is validated. The [physical validation matrix (#312)](kernel/docs/gpu-physical-validation.md) distinguishes inventory, host simulation, VirGL, passthrough and native evidence.
- [x] Baseline measurements of CPU 0 affinity and per-core scheduler telemetry ([#320](https://github.com/JavierRodriguez78/KOs-System/issues/320))
- [ ] Further SMP scheduling and load balancing ([#319](https://github.com/JavierRodriguez78/KOs-System/issues/319))
- [ ] Extended hardware identification ([#327](https://github.com/JavierRodriguez78/KOs-System/issues/327))
- [ ] Multi-account mail client and notifications ([#361](https://github.com/JavierRodriguez78/KOs-System/issues/361))
- [ ] Complete protected `/bin` audit and regression ([#438](https://github.com/JavierRodriguez78/KOs-System/issues/438))
- [ ] Final CI optimisation verification ([#466](https://github.com/JavierRodriguez78/KOs-System/issues/466))
- [ ] Multidomain adaptive supervisor and larger neural model ([#513](https://github.com/JavierRodriguez78/KOs-System/issues/513))
- [ ] Evidence-based web technology/resource inventory ([#502](https://github.com/JavierRodriguez78/KOs-System/issues/502))
- [ ] Full USB stack

## Contributing

Contributions, bug reports and ideas are welcome.

1. Fork the project.
2. Create a feature branch: `git checkout -b feature/my-feature`.
3. Commit your changes: `git commit -m "Feat: Add my feature"`.
4. Push the branch: `git push origin feature/my-feature`.
5. Open a pull request.

Please describe how you tested the change (QEMU target, graphics card, text or graphics mode).

## License

Distributed under the BSD 3-Clause License.

---

<div align="center">

⌨️ with ❤️ by [Xavi Rodriguez](https://github.com/JavierRodriguez78)

</div>
