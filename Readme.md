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

KOs-System is a learning project: a monolithic kernel that boots through GRUB, brings up its own memory management, interrupt handling, preemptive scheduler and drivers, and ends in a small graphical desktop with a login screen, windows, a taskbar and a shell that runs ELF programs from a FAT32 disk.

It is not intended for production use. It is meant to be read, run, broken and improved.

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
- Boot stages with timing summary, kernel panic handling and a serial console for logs.

### Processes and multitasking
- **Preemptive priority scheduler** with real context switches: the timer preempts, and `yield`, `sleep`, `block` and `exit` switch through a software interrupt.
- Five priority levels with time slices, plus an idle thread that halts the CPU.
- Threads, mutexes, semaphores, condition variables, pipes and message queues.
- ELF32 loader: programs in `/bin/*.elf` run from the shell or as spawned processes.

### Drivers
- PS/2 keyboard and mouse, including the **VMware absolute pointer** (the mouse stays in sync with the host cursor under QEMU).
- ATA disk access with **FAT32** (and FAT16) filesystem support.
- Framebuffer graphics through VESA/Bochs VGA and a **VMware SVGA II** backend with a hardware cursor and accelerated screen updates.
- PCI enumeration, RTC, network cards (Intel e1000 plus Realtek drivers in progress) and an early USB (UHCI/HID) stack.

### Desktop
- Compositor with a 1280×800 default mode, double buffering and redraws only when something changes.
- Login screen, movable windows, a taskbar and an application menu fed by `.desktop` files.
- Built-in apps: process monitor, hardware dashboard, file browser and clock.
- Desktop widgets: CPU/memory load with history graphs, and network status (interface, link, DHCP/static, IP/prefix, gateway, MAC and DNS).
- Graphical terminal with scrollback (PageUp/PageDown).

### Shell and userland
- Shell with the same prompt and commands in text and graphics mode; system commands run in their own threads.
- Userland programs: `ls`, `cat`, `echo`, `pwd`, `cd`, `mkdir`, `mv`, `tree`, `free`, `date`, `top`, `lscpu`, `lshw`, `ifconfig`, `ping`, `traceroute`, `ss`, `reboot`, `shutdown` and more.
- Kernel services: user accounts and login, journal, network manager (IPv4, ARP, ICMP, UDP, DNS), init daemon with `services.cfg`.

## Quick start with Docker

The fastest way to try KOs needs nothing but Docker. The image compiles the OS from source and runs it in QEMU; you see the screen in your browser.

```bash
make docker-build    # build the image (compiles the ISO and the data disk)
make docker-run      # boot KOs in the background
```

After about 40 seconds open **<http://localhost:6080/vnc.html?autoconnect=1&resize=scale>** and log in as `root` / `root`. Any VNC client on `localhost:5900` works too.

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
| `VGA` | `vmware` | Graphics card: `vmware` (VMware SVGA backend, hardware cursor) or `std` (plain VGA, CPU compositor). |
| `MEM` | `512` | Guest RAM in MB. |
| `PERSIST` | `0` | `1` keeps the data disk in the Docker volume `kos-data`, so files survive restarts. With `0` every run starts from a clean disk. |
| `KVM` | `0` | `1` passes `/dev/kvm` to QEMU. Experimental: boot currently hangs in the e1000 driver under KVM, so TCG is the default. |
| `NOVNC_PORT` | `6080` | Host port for the browser client. |
| `VNC_PORT` | `5900` | Host port for VNC clients. |
| `IMAGE` / `CONTAINER` | `kos-system` / `kos` | Image and container names. |

> [!NOTE]
> Ports are published on `127.0.0.1` only because the VNC server has no password. The keyboard layout inside KOs is Spanish, so a few symbols may differ from what your browser layout sends.

The Docker files live in [`docker/`](docker): the multi-stage [`Dockerfile`](docker/Dockerfile) and the [`entrypoint.sh`](docker/entrypoint.sh) that launches QEMU. Inside the container the entrypoint also honours `KOS_VGA`, `KOS_MEM` and `KOS_ACCEL`.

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
| FAT32 data disk with `/bin`, `/etc` and the desktop entries | `disk.img` |

### Build targets

| Target | Description |
|---|---|
| `all` (default) | Kernel binary and all userland apps. |
| `apps` | Only the `/bin/*.elf` programs. |
| `iso` | GRUB bootable ISO. |
| `diskimg` | 128 MB FAT32 `disk.img` populated from `disk/`. |
| `vdi` | VirtualBox disk converted from `disk.img`. |
| `docs` | Doxygen API documentation (needs `doxygen` and `graphviz`). |

## Running in QEMU

```bash
cmake --build build --target qemu-gtk
```

| Target | Display | Notes |
|---|---|---|
| `qemu-gtk` | GTK window, scalable | **Recommended.** VMware SVGA backend; serial log in `build/serial.log`. |
| `qemu-gtk-std` | GTK window | Plain VGA card, to compare against the GPU backend. |
| `qemu` | GTK window | VMware SVGA with the serial console on the terminal. |
| `qemu-usb` | GTK window | Enables USB keyboard and mouse. |
| `qemu-log` | GTK window | Snapshot mode with verbose guest-error logging. |
| `qemu-ro` | SDL window | Snapshot mode: the disk image is never modified. |
| `qemu-vvfat` | SDL window | Maps the host `disk/` folder as the FAT drive. |
| `qemu-inbound-test` | Headless | Forwards host port 5555 (TCP/UDP) for network tests. |
| `debug` / `gdb` | SDL window | Start halted with a GDB stub; `gdb` also attaches GDB. |

The GRUB menu offers three entries: **graphic mode** (default), **graphic mode (debug)** and **text mode**.

## Using KOs

### Accounts

| User | Password | Notes |
|---|---|---|
| `root` | `root` | Superuser |
| `user` | `user` | Regular account |

On the login screen press <kbd>Tab</kbd> to move to the password field and <kbd>Enter</kbd> to sign in.

### Desktop

- The taskbar lists open windows; click one to focus, minimize or restore it.
- <kbd>+</kbd> opens a new terminal, <kbd>A</kbd> opens the application menu and <kbd>R</kbd> reboots.
- The terminal starts minimized: click **Shell** in the taskbar.

### Shell

Type `help` for the full list. A few examples:

```text
root@kos:/# ls bin
root@kos:/# echo hello from kos
root@kos:/# free          # memory usage
root@kos:/# ps            # scheduler view: running, ready and sleeping tasks
root@kos:/# threads       # every thread with its state and priority
```

Any command that is not built in runs `/bin/<command>.elf` from the data disk. To add your own program, drop a C file in `kernel/application/`, register it in `kernel/cmake/CMakeLists.txt` and rebuild the `diskimg` target.

Further reading: [networking](kernel/docs/networking.md), [user management](kernel/docs/user_management.md) and [boot stages](kernel/docs/boot_stages.md).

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
├── disk/                    Files copied into disk.img (/bin, /etc, /usr/share/desktop)
├── docs/media/              Logo and screenshots
└── kernel/
    ├── arch/x86/            Boot files, GDT, interrupts, PIC, RTC
    ├── application/         Userland programs built as /bin/*.elf
    ├── cmake/               Build definition (targets, apps, ISO, QEMU)
    ├── include/             Kernel headers
    └── src/
        ├── console/         TTY, logger, shells
        ├── drivers/         Keyboard, mouse, ATA, GPU, network, USB, VGA
        ├── fs/              FAT16 / FAT32
        ├── graphics/        Framebuffer, compositor, terminal
        ├── memory/          PMM, paging, heap
        ├── net/             Ethernet, ARP, IPv4, ICMP, UDP, DNS
        ├── process/         Scheduler, threads, sync, pipes, message queues
        ├── services/        Service manager, window manager, users, network
        └── ui/              Widgets, login screen, cursor, input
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
- [ ] User mode (ring 3) and per-process address spaces
- [ ] Complete e1000 TX/RX and a TCP stack
- [ ] Full USB stack
- [ ] SMP support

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
