<div align="center">

# KOs-System

**A hobby operating system for 32-bit x86, written from scratch in C++17 and assembly.**

![Language](https://img.shields.io/badge/language-C%2B%2B17%20%2B%20ASM-blue)
![Architecture](https://img.shields.io/badge/arch-x86%20(i386)-informational)
![Boot](https://img.shields.io/badge/boot-Multiboot%201%20%2F%202-success)
![Runs on](https://img.shields.io/badge/runs%20on-QEMU%20%7C%20Docker-orange)
![License](https://img.shields.io/badge/license-BSD--3--Clause-lightgrey)

<img src="docs/media/screenshot-shell.png" alt="KOs desktop with the shell, file browser and hardware dashboard" width="860">

</div>

---

KOs-System is a learning project: a monolithic kernel that boots through GRUB, brings up its own memory management, interrupt handling, a preemptive multiprocessor scheduler and drivers, and ends in a small graphical desktop with a login screen, windows, a taskbar and terminals that run ELF programs from a FAT32 disk, several at the same time, each in its own memory and spread over the CPUs. Programs can open their own windows and draw 2D or 3D graphics (a CPU renderer with perspective, depth buffer and textures). It plays sound too: an Intel HD Audio driver, a mixer that several programs share, and a music player window for WAV and Ogg Vorbis. With a VirGL virtio-gpu the host's graphics card draws 3D windows and puts the desktop together. It even ships a C compiler and an IDE with projects, so you can write, build and run programs, graphical ones included, inside KOs itself.

It is not intended for production use. It is meant to be read, run, broken and improved.

### Protected mode and legacy compatibility

The default GRUB entries launch external programs in **Ring 3**. Start with
**runuser**, **runuser ifconfig**, or a KCC project with **target=ring3**
and a **.uelf** output under **/home/users/<UID>**. The graphical IDE can
create and run these projects; the file browser can open the resulting
program in a terminal. The i386 pilot supports bounded console and FAT32
I/O, 2D windows and events, PCM output, and a read-only network snapshot.
Its compiler, `kcc-user`, has `float`, `double`, `long long`, a C runtime and
the 3D renderer: the first-person shooter **Ceniza** is built and played this
way, from `/home/examples/ceniza`.

The bundled older ELFs (including the standalone text IDE and Faro),
external init scripts and PID 1 are not migrated. Choose a clearly
labelled **LEGACY** boot entry to run trusted old tools. Ordinary
shell commands, desktop entries, compilation projects and file
extensions cannot switch the boot mode. Ring 0 compatibility is **not
an isolation boundary**; never use it for untrusted binaries.

In protected mode, the bundled `echo`, `pwd`, read-only `ifconfig`,
`ls` / `dir`, `cat`, `tree`, `mkdir`, `mv` and `rm` commands run in Ring 3.
They can read the examples and the signed-in user's private directory;
write operations are limited to that private area. `mv` never overwrites
and `rm` does not delete directories. Invoking their old `.elf` files
is still blocked.

The protected shell also runs date and free in Ring 3, using read-only
clock and memory snapshots. The desktop Clock entry uses the same date
applet; it does not run the old ELF in protected mode.

See [the Ring 3 design](kernel/docs/ring3.md),
[the syscall ABI](kernel/docs/user_syscall_abi.md) and
[the remaining application migrations](kernel/docs/ring3-app-migration.md).


## Table of contents

- [Screenshots](#screenshots)
- [Features](#features)
- [Quick start with Docker](#quick-start-with-docker)
- [Building from source](#building-from-source)
- [Running in QEMU](#running-in-qemu)
- [Using KOs](#using-kos)
- [Debugging](#debugging)
- [Project layout](#project-layout)
- [Roadmap](#roadmap)
- [Contributing](#contributing)
- [License](#license)

## Screenshots

| Login | Desktop and process monitor |
|:---:|:---:|
| <img src="docs/media/screenshot-login.png" width="420" alt="Login screen"> | <img src="docs/media/screenshot-desktop.png" width="420" alt="Process monitor"> |
| **Hardware dashboard** | **File browser** |
| <img src="docs/media/screenshot-hardware.png" width="420" alt="System hardware info"> | <img src="docs/media/screenshot-files.png" width="420" alt="File browser"> |

## Features

### Kernel core
- Multiboot 1 (text mode) and Multiboot 2 (graphics mode) boot through GRUB.
- GDT, IDT, PIC remapping, exception diagnostics and a PIT-driven system tick (100 Hz).
- Physical memory manager (bitmap), paging and a kernel heap.
- **One address space per program**: every program gets its own page directory, with a private 16 MiB program region and its own arguments and working directory, so programs in different terminals run at the same time.
- **Floating point in every thread**: the scheduler saves and restores each thread's x87 FPU state, so programs and their worker threads can compute in `float`/`double` at the same time (`fputest` checks it).
- **SMP**: all the CPUs QEMU provides (up to 16) are started through ACPI/MADT and the local APIC, and run threads. **Programs run on whichever CPU is free**, so several programs each get a core; kernel services that are only safe on one CPU (terminals, files, network) run on CPU 0 for the length of the call, and processors wake each other with an IPI ([multiprocessor support](kernel/docs/smp.md)).
- **User mode (Ring 3) by default**: external programs run isolated in Ring 3, each in its own address space, and talk to the kernel only through a versioned system call ABI with handles (console, files, windows, sound, network diagnostics). A program's fault ends only that program, and its pages are freed when it exits. Old Ring 0 programs need the explicit **LEGACY** boot entry ([Ring 3 design](kernel/docs/ring3.md), [system calls](kernel/docs/user_syscall_abi.md)).
- Boot stages with timing summary, kernel panic handling and a serial console for logs.

### Processes and multitasking
- **Preemptive priority scheduler** with real context switches: the timer preempts, and `yield`, `sleep`, `block` and `exit` switch through a software interrupt.
- Five priority levels with time slices, plus an idle thread per CPU that halts it.
- Threads, mutexes, semaphores, condition variables, pipes and message queues.
- ELF32 loader: programs in `/bin/*.elf` run from the shell or as spawned processes, on any CPU. Programs can start other programs (`system()`), create worker threads that also run on any CPU, and their memory is freed when they end or are ended.
- Per-terminal key queues and a locked filesystem, so concurrent programs do not get in each other's way.

### Drivers
- PS/2 keyboard and mouse, including the **VMware absolute pointer** (the mouse stays in sync with the host cursor under QEMU).
- ATA disk access with **FAT32** (and FAT16) filesystem support, including **VFAT long file names** (spaces, accents, UTF-8) with their 8.3 aliases kept, for creating, renaming and deleting files ([VFAT](kernel/docs/vfat.md)).
- Framebuffer graphics through VESA/Bochs VGA and a **VMware SVGA II** backend with a hardware cursor and accelerated screen updates. A **virtio-gpu with VirGL** draws 3D with the host's GPU (resources, fences, shaders, depth, culling and textures), and when it is the display the desktop is [composed by the GPU](kernel/docs/virtio_gpu.md#the-desktop-on-the-device).
- **Intel HD Audio**: controller reset, codec discovery, an analog output route and DMA playback ([HD Audio driver](kernel/docs/audio_hda.md)).
- PCI enumeration, RTC, network cards (Intel e1000 plus Realtek drivers in progress) and an early USB (UHCI/HID) stack.

### Desktop
- Compositor with a 1280×800 default mode, double buffering and redraws only when something changes.
- Login screen, movable windows, a taskbar (a click brings the window to the front, a second one minimizes it) and an application launcher fed by `.desktop` files (mouse or keyboard).
- **Right-click context menus** on the desktop (Terminal, Files, IDE, Applications), in the file browser, in the IDE and in programs' own windows.
- Built-in apps: **IDE** for C programs and projects, **process monitor** (per-CPU meters, sortable thread list, end/stop/resume/priority), hardware dashboard (CPU, graphics with every display adapter and the GPU's 3D state, memory, storage, network, **audio**, PCI and controllers), file browser and clock.
- **File browser** with long names, open/edit in the IDE, copy and paste, rename, new folder and delete with a confirmation dialog ([file browser](kernel/docs/desktop_apps.md#file-browser)).
- Desktop widgets, a row of equal tiles along the top that always stays behind the windows: network status (interface, link, DHCP/static, IP/prefix, gateway, MAC and DNS), CPU/memory load with history graphs (plus GPU use and VRAM when there is 3D), and the clock.
- Graphical terminal with scrollback (PageUp/PageDown).

### Graphics for programs
- **2D API, `<kos/gfx.h>`** ([graphics API](kernel/docs/gfx_api.md)): ELF programs open their own windows (up to 4 each), present XRGB8888 frames and read keyboard, mouse, focus and close events. A stable C ABI: no framebuffer pointers, no compositor classes. Right-clicks reach the program, and `<kos/context_menu.h>` helps it draw its own menu. Try `gfxdemo`.
- **3D renderer, `<kos/gfx3d.h>`** ([3D renderer](kernel/docs/gfx3d.md)): 16.16 fixed point (no FPU), model/view/projection matrices, clipping against the view volume, back-face culling, a depth buffer and perspective-correct UV textures. It draws into the program's own buffer and shows it through the 2D API. Try `cube3d`: about 98 fps at 320x240 in QEMU with 2 CPUs. It runs on the CPU, or on the GPU when QEMU gives KOs one with VirGL ([virtio-gpu driver](kernel/docs/virtio_gpu.md)): `auto`, `software` and `hardware` modes, and the reason for the choice ([backends](kernel/docs/gfx3d.md#backends)). When the virtio-gpu is also the display, a 3D frame goes to the screen without being copied back to memory. `gpuinfo` shows the device's state, and programs read it with `kos_gpu_info()` (`<kos/gpu.h>`). `gputri` shows one turning in a window, and `gpuscene` a scene with depth and textures next to the CPU renderer's. `tools/gpu_profile.py` measures `cube3d` on the CPU, on llvmpipe and on the host's GPU, and checks from the host which of them drew ([host GPU or host CPU](kernel/docs/virtio_gpu.md#host-gpu-or-host-cpu)). Booted natively, 3D stays on the CPU ([native GPU](kernel/docs/gpu_native.md)).
- Both work from programs built with gcc and from programs compiled inside KOs with `kcc`; `/home/examples` has `ventana.c` (2D) and `cubo.c` (3D) to run from the IDE.

### Sound
- **Audio API, `<kos/audio.h>`** ([audio API](kernel/docs/audio_api.md)): programs open playback streams and write PCM frames. Up to eight streams play at once and are **mixed**, each with its own volume and mute, under a master volume. Mono is widened to stereo, and **44.1 kHz is converted** to the card's 48 kHz (and back), with exact duration and pitch.
- **`playwav`** ([WAV player](kernel/docs/playwav.md)) plays WAV files from the disk in blocks, so a file of several minutes uses as little memory as a short one. It refuses truncated or inconsistent files with the reason, and Esc stops it.
- **`playogg`** ([Ogg Vorbis player](kernel/docs/playogg.md)) plays compressed music: a 24 s song takes 158 KB instead of 4.5 MB. It decodes in the program (stb_vorbis), one checked Ogg page at a time, in fixed memory; a damaged or cut file stops with the reason.
- **Music Player** ([player](kernel/docs/player.md)): a window that lists the WAV and Ogg files on the disk and plays them with the mouse or the keyboard: play/pause (resuming where it paused), stop, previous/next, a progress bar to jump in WAV files, and volume. Open it from the application menu or with `player`.
- An original startup chime in `/usr/share/sounds/startup.wav`.
- The sound card shows in the hardware dashboard and in `lshw`, and `hdainfo` dumps the controller and codecs. In Docker the sound plays through the host's PulseAudio (WSLg on Windows).

### Shell and userland
- Shell with the same prompt and commands in text and graphics mode; system commands run in their own threads. Paths with spaces and accents work in quotes (`cd "/home/mi proyecto"`).
- Userland programs: `ls`, `cat`, `echo`, `pwd`, `cd`, `mkdir`, `mv`, `rm`, `tree`, `free`, `date`, `top` (htop-like, per-CPU), `lscpu`, `lshw`, `ifconfig`, `ping`, `traceroute`, `ss`, `smpbench`, `fputest`, `gfxdemo`, `cube3d`, `gpuinfo`, `gputri`, `gpuscene`, `playwav`, `playogg`, `player`, `audiodemo`, `reboot`, `shutdown` and more.
- **`kcc`**, a C compiler that runs inside KOs and writes ELF programs (as `kcc-user`, isolated in Ring 3, with floating point, `long long` and the 3D renderer), and **`ide`**, a text-mode editor that compiles and runs them, single files or `.kcc` projects.
- Kernel services: user accounts and login, journal, network manager (IPv4, ARP, ICMP, UDP, DNS), init daemon with `services.cfg`.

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
| `NET` | `user` | `tap` uses a routed NAT instead of QEMU user-mode networking, so `traceroute` shows real hops (needs `NET_ADMIN` and `/dev/net/tun`). |
| `PERSIST` | `0` | `1` keeps the data disk in the Docker volume `kos-data`, so files survive restarts. With `0` every run starts from a clean disk. |
| `KVM` | `0` | `1` passes `/dev/kvm` to QEMU. Experimental: boot currently hangs in the e1000 driver under KVM, so TCG is the default. |
| `AUDIO` | `auto` | The guest has an Intel HD Audio card, so programs such as `audiodemo` find a device. `pa` plays its sound through the host's PulseAudio: WSLg on Windows (`/mnt/wslg/PulseServer`), or PulseAudio/PipeWire on Linux (`$XDG_RUNTIME_DIR/pulse/native`). The socket is mounted in the container, since noVNC carries no sound. `auto` picks `pa` when one of those sockets exists, else `none`, which discards the sound. `wav` writes it to `output/kos-audio.wav` (complete after `make docker-stop`); `off` removes the card. Set `PULSE_SOCKET=/path` for another socket. |
| `AUDIO_TEST` | (empty) | `<hz>:<ms>`, for example `440:1000`: KOs plays that tone once at boot (for checking the WAV). |
| `NOVNC_PORT` | `6080` | Host port for the browser client. |
| `VNC_PORT` | `5900` | Host port for VNC clients. |
| `IMAGE` / `CONTAINER` | `kos-system` / `kos` | Image and container names. |

> [!NOTE]
> Ports are published on `127.0.0.1` only because the VNC server has no password. The keyboard layout inside KOs is Spanish, so a few symbols may differ from what your browser layout sends.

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
| Userland programs | `disk/bin/*.elf` |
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
| `telemetry_tests` / `cpu-telemetry-test` | Host tests of the CPU telemetry's samples and of the CPU model against its Python reference; in QEMU, the telemetry at rest and under a background load, and the model's self-check ([CPU telemetry](kernel/docs/cpu_telemetry.md), [CPU model](kernel/docs/cpu_model.md)). `cpu-quota-test` checks the background CPU quota's rules, limit and lapse in QEMU ([CPU quota](kernel/docs/cpu_quota.md)), and `cpu-adaptive-test` that the adaptive service only observes ([adaptive service](kernel/docs/cpu_adaptive.md)). |
| `ring3-policy-test`, `ring3-process-test`, `ring3-syscall-test`, `ring3-media-test`, ... | The checks of the **Ring 3** CI workflow (`.github/workflows/ring3.yml`): the launch policy, CPL3, memory permissions, faults, reaping, the ABI, windows and sound, with 1 and 4 CPUs ([Ring 3](kernel/docs/ring3.md#comprobación)). |
| `gfx3d_tests` | Builds and runs the host tests of the 3D renderer (rasterizer, pipeline, depth, textures, backend choice) with ASan/UBSan, after checking that the i386 library needs no libgcc. |
| `ceniza_tests` | Host tests of the game Ceniza with ASan/UBSan: maps, collisions, monsters and weapons, the textures, the light and shadows, whole frames drawn with libgfx3d, and the sound mixer. |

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

The GRUB menu offers three entries: **graphic mode** (default), **graphic mode (debug)** and **text mode**.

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

On the login screen press <kbd>Tab</kbd> to move to the password field and <kbd>Enter</kbd> to sign in.

### Desktop

- The taskbar lists open windows; click one to focus, minimize or restore it.
- <kbd>+</kbd> opens a new terminal, <kbd>A</kbd> opens the application launcher and <kbd>R</kbd> opens the power menu (root only, with confirmation).
- The launcher opens an entry with a click, or with the arrows (or its first letter) and <kbd>Enter</kbd>; <kbd>Esc</kbd> or a click outside closes it. Entries come from `/usr/share/desktop/*.desktop` ([desktop apps](kernel/docs/desktop_apps.md)).
- Right-click the empty desktop for a menu with Terminal, Files, IDE and Applications; right-click a file in the file browser to open, edit, copy, paste, rename or delete it.
- The terminal starts minimized: click **Shell** in the taskbar.
- In a graphical terminal, click **+** to open a tab, a tab to switch, or **x** to close it. Up to four tabs share a window but each keeps its own shell thread, directory, input, and scrollback. Only the background is translucent. The text console is unchanged.
- Every terminal runs its own programs: start `top` in one and keep working in another. Keys go only to the program of the terminal you type in.
- The **Process Monitor** shows every thread with its CPU, core, time, stack and disk I/O; select one to end, stop, resume it or change its priority.
- Programs started from different terminals run on different cores: start `cube3d` in three terminals (<kbd>+</kbd>) with 4 CPUs and the Process Monitor shows them on CPUs 1, 2 and 3 while CPU 0 keeps the desktop.

### Shell

Type `help` for the full list. A few examples:

```text
root@kos:/# ls bin
root@kos:/# echo hello from kos
root@kos:/# free          # memory usage
root@kos:/# ps            # scheduler view: running, ready and sleeping tasks
root@kos:/# threads       # every thread with its state and priority
```

Any command that is not built in runs `/bin/<command>.elf` from the data disk. To add your own program, drop a C file in `kernel/application/`, register it in `kernel/cmake/CMakeLists.txt` and rebuild the `diskimg` target. For an existing working disk, copy the new executable offline; rebuilding only updates the template.

### Writing C programs inside KOs

In the protected text console, open `ide` and use **F4** to create a project
inside your own home, **F5** to build it and **F9** to run its `.uelf`.
The examples below using plain `kcc` and `.elf` apply to LEGACY mode.

```text
root@kos:/# cd home
root@kos:/home# kcc hola.c          # writes hola.elf next to the source
root@kos:/home# ./hola
root@kos:/home# ide hola.c          # editor: F5 compiles, F9 runs
```

The desktop **IDE** (launcher, or open a `.c` file from the file browser) does the same in a window: **Compile** (F5) shows the errors and jumps to the first one, **Run** (F9) runs the program in a terminal. Examples live in `/home/examples`. `/bin` is reserved for system programs.

Bigger programs are **projects**: a `project.kcc` manifest names the entry file, the output, the run folder and arguments, and the source folders and assets. Open one from the file browser or with `ide project.kcc`; the desktop IDE shows its tree beside the editor, F5 builds the entry, F9 runs the result, and a click on an error opens the file it is in. **New** in the IDE (F4 in the text `ide`) starts a wizard that creates a project folder with `project.kcc` and `main.c`. See [kcc and the IDE](kernel/docs/kcc.md).

### Graphical programs

Programs built with the project's toolchain can open windows through `<kos/gfx.h>` ([graphics API](kernel/docs/gfx_api.md)). On the desktop, run the demo from a terminal:

```text
root@kos:/# gfxdemo          # one 320x200 window
root@kos:/# gfxdemo 2        # two windows, to try focus changes
```

Hold an arrow key to move the square of the focused window; <kbd>Esc</kbd> or the close button closes a window. In text mode the demo says it needs the graphical desktop.

`cube3d` draws a textured cube with the [3D renderer](kernel/docs/gfx3d.md): arrows turn it, space stops it, `c` and `d` switch culling and the depth buffer, <kbd>Esc</kbd> quits; it prints which renderer draws and its frame rate (`cube3d 640 480` for a bigger window, `--software` or `--hardware` to force the renderer, `--copy` to read every frame back into memory).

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
root@kos:/# hdatone 440 2000                          # the same, straight through the driver
root@kos:/# hdainfo                                   # controller, codecs and output route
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
hardware and mixer diagnostics remain legacy-only, as do `hdatone` and
`hdainfo`. The Music Player opens from **A → Music Player** in protected
mode, or with `player [FILE...]` in a graphical terminal. It uses isolated
windows and audio streams and lists only authorized media directories.

Further reading: [programs and their memory](kernel/docs/processes.md), [multiprocessor support](kernel/docs/smp.md), [desktop apps](kernel/docs/desktop_apps.md), [kcc and the IDE](kernel/docs/kcc.md), [graphics API](kernel/docs/gfx_api.md), [3D renderer](kernel/docs/gfx3d.md), [Ceniza](kernel/docs/ceniza.md), [virtio-gpu](kernel/docs/virtio_gpu.md), [audio API](kernel/docs/audio_api.md), [HD Audio driver](kernel/docs/audio_hda.md), [WAV player](kernel/docs/playwav.md), [Ogg Vorbis player](kernel/docs/playogg.md), [Music Player](kernel/docs/player.md), [VFAT long names](kernel/docs/vfat.md), [Ring 3 contract](kernel/docs/ring3.md), [networking](kernel/docs/networking.md), [user management](kernel/docs/user_management.md), [boot stages](kernel/docs/boot_stages.md), [CPU telemetry](kernel/docs/cpu_telemetry.md), [the CPU model](kernel/docs/cpu_model.md), [the background CPU quota](kernel/docs/cpu_quota.md) and [the adaptive CPU service](kernel/docs/cpu_adaptive.md).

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
        ├── net/             Ethernet, ARP, IPv4, ICMP, UDP, DNS
        ├── process/         Multi-CPU scheduler, threads, sync, pipes, message queues
        ├── services/        Service manager, window manager, users, network
        └── ui/              Widgets, login screen, launcher, IDE, process monitor, program windows
```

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
- [x] Programs spread over the CPUs
- [x] C compiler (kcc) and IDE inside KOs
- [x] Graphics API for programs: windows, frames and events
- [x] CPU 3D renderer with depth buffer and textures
- [x] Sound: Intel HD Audio driver, audio API with mixing, volume and 44.1/48 kHz conversion
- [x] WAV playback from the disk (`playwav`), sound in Docker through the host's PulseAudio
- [x] Ogg Vorbis playback (`playogg`)
- [x] Music Player window, and mouse events for program windows
- [x] VFAT long file names in the filesystem, shells, file browser and kcc
- [x] virtio-gpu with VirGL: 3D drawn by the host's GPU, also in Docker, and the desktop composed by the GPU
- [x] Right-click context menus, file actions in the file browser
- [x] Projects in the IDE (`.kcc` manifests, project tree, New Project wizard)
- [x] A first-person shooter (`ceniza`) on gfx3d and the audio API, compiled by `kcc-user` and run in Ring 3
- [ ] Relative mouse (pointer capture) for programs, and distance fog in gfx3d
- [ ] Sound on real hardware (#40); blocked until a machine is available, see [what stops it](kernel/docs/audio_hda.md#real-hardware-39-40)
- [x] User mode (Ring 3) and memory protection between kernel and programs, on by default and checked in CI with 1 and 4 CPUs; the remaining Ring 0 programs are listed in [the migration plan](kernel/docs/ring3-app-migration.md)
- [ ] Complete e1000 TX/RX and a TCP stack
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
