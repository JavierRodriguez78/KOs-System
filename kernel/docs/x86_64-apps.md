# x86-64 session: base applications, SDK and KCC (#389)

Part of the x86-64 port (tracker #378). After the drivers of #388, the
x86-64 kernel mounts a FAT32 data partition from its boot disk and starts
`/bin/sh.elf` from it in the desktop's terminal. The shell runs the file
commands and a Ring 3 graphical program. All of them are ELF64 programs
built from the same sources as on i386.

```
cmake --build build-x86_64 --target apps64          # the programs and the data tree
cmake --build build-x86_64 --target efi-image       # GPT: ESP + KOS64DATA
cmake --build build-x86_64 --target heap64_tests    # host: the kernel heap
cmake --build build-x86_64 --target files64_tests   # host: the file service over the real FAT32 driver
cmake --build build-x86_64 --target apps-test       # OVMF: shell, files, a window, the disk afterwards
```

To try it by hand, boot a copy of the image. Writes land in the copy's
KOS64DATA partition and nowhere else:

```
cp build-x86_64/x86_64/kos-x86_64-uefi.img /tmp/kos64.img
cp /usr/share/OVMF/OVMF_VARS_4M.fd /tmp/vars.fd
qemu-system-x86_64 -machine q35 -smp 4 -m 512 -serial stdio \
  -drive if=pflash,format=raw,unit=0,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
  -drive if=pflash,format=raw,unit=1,file=/tmp/vars.fd \
  -drive file=/tmp/kos64.img,format=raw,if=virtio
```

Then type in the terminal: `ls -l /bin`, `cd /home`, `cat readme.txt`,
`mkdir notes`, `echo hi > notes/a.txt`, `gfxdemo` (the arrows move the
square, Esc closes it). The keyboard is US only; see
[x86_64-drivers.md](x86_64-drivers.md).

## The image

`tools/x64_efi_image.py --data-dir DIR [--data-mib N]` adds a second GPT
partition to the UEFI image of #382:

| | Partition 1 | Partition 2 |
|---|---|---|
| Type | EFI system partition | KOs data, `4B4F5336-3634-4441-5441-4B4F53363464` |
| Name / FAT label | `EFI system partition` / `KOS-ESP` | `KOS64DATA` / `KOS64DATA` |
| Contents | GRUB, grub.cfg, the kernel | `/bin/*.elf`, `/home/readme.txt`, `/tmp` |

It is built the same way every time: the volume serial, the GUIDs and the
file times are fixed.

The x86-64 kernel finds partition 2 by its type GUID and its name, after
checking the header and the array CRC32 (`gpt64.hpp`). It mounts the
partition with the common FAT32 driver (`src/fs/fat32.cpp`) through a view
of the disk that starts at the partition's first sector. Writes are limited
twice:

- **The driver.** virtio-blk writes only inside that partition's sectors,
  besides the scratch sector of the test disks of #388. The check is in the
  driver's only request path.
- **The file service.** Programs may write only below `/home` and `/tmp`;
  `/bin` and the root are read-only to them (`x64_files.hpp`, the i386
  rules).

Without such a partition (BIOS ISO, the ESP-only image of `desktop-test`),
the session says so on the serial line. The terminal then stays with the
kernel's monitor of #388.

## The programs

| Program | Source | Notes |
|---|---|---|
| `sh` | `arch/x86_64/user/apps/sh.c` (new) | `cd`, `pwd`, `echo [> \| >>]`, `help`, `exit`; anything else is `/bin/NAME.elf` (EXEC + WAIT); `"quotes"` |
| `ls` | `user/ls.c` (i386's) | `-l`, `-a` |
| `cat`, `mkdir [-p]`, `rm`, `mv` | `arch/x86_64/user/apps/*.c` (new) | portable sources (only the i386 file syscalls), packaged for x86-64 only |
| `gfxdemo` | `application/gfxdemo.c` (i386's) | a window: present, key and focus events, close box |

They link against one runtime, the one the i386 Ring 3 demos use:
`user/gfx_demo_runtime.c`, `src/libc/stdio.c`, `src/lib/libc/string.c` and
the 8x8 font. They start from `sdk/crt0_main.S`: `_start` gets `argc` and
`argv` in RDI and RSI from EXEC, calls `main`, and exits with its value.
Programs are compiled as on i386 (`-Dmain=kos_demo_main`), so a source
builds unchanged for both.

The kernel starts the shell when the volume is mounted, and starts it again
one second after it ends. A program ending by a fault is reported by the
shell (`ended by a fault, vector N`). Its windows and open files are freed
by the kernel.

### Packaging: ELF32 and ELF64 never mixed

- The x86-64 programs go only to `build-x86_64/x86_64/user/apps/` and to
  the KOS64DATA tree `build-x86_64/x86_64/data/bin`.
- The i386 programs stay in the i386 `disk.img`.
- The x86-64 build has no `diskimg` target. If called, it says which target
  replaces it.
- The x86-64 kernel refuses ELF32 files (`elf64_tests` checks the fixture
  and every program in the package).

## System calls served by the x86-64 session

The numbers and records are those of `kos/user_syscall.h`. The x86-64
mirror (`user_syscall64.h`) checks them with `static_assert`.

| Group | Calls |
|---|---|
| Process | `EXIT`, `WRITE` (stdout, stderr), `YIELD`, `SLEEP_TICKS`, `UPTIME_MS`, `PROCESS_INFO` (pid, uid 1000, cwd), `WAIT`, `EXEC` (118), `CHDIR` (117) |
| Console | `CONSOLE_READ`: one byte of a typed line, or `E_AGAIN` |
| Files | `FILE_OPEN` (read, append), `FILE_READ`, `FILE_WRITE` (64 KiB at most a call), `FILE_CLOSE`, `FILE_LIST`, `FILE_MKDIR` (with parents), `FILE_RENAME`, `FILE_REMOVE`; 8 handles per process |
| Windows | `GFX_OPEN`, `GFX_PRESENT`, `GFX_NEXT_EVENT` (with a timeout), `GFX_CLOSE`; 4 windows, up to 1024x720, events as in `kos/gfx.h` |

`CHDIR` and `EXEC` were the i386 kernel's own path calls (a shell inside the
kernel). They are now numbered for programs. The i386 kernel does not serve
them, so its programs are unchanged.

## Audit: what depended on i386 sizes

| Where | What | Now |
|---|---|---|
| `user/diagnostic_io.h`, `user/gfx_demo_runtime.c`, `include/kos/user_media.h`, `user/ls.c` | pointers passed as `(uint32_t)` | `uintptr_t`; the x86-64 `kos_user_syscall3` passes 64-bit registers |
| `include/kos/user_syscall.h` | only an i386 `int $0x80` stub | an x86-64 stub too (`int $0x83`, RAX selector, RDI/RSI/RDX) |
| `include/kos/gfx.h` | the surface (pixels pointer) is 32 bytes on x86-64, 28 on i386 | both layouts checked by `static_assert`; the kernel reads each with its own size |
| `src/fs/fat32.cpp` | a cluster buffer at the fixed physical address `0x30000` | x86-64: a 64 KiB static buffer, clusters larger refused; i386 unchanged |
| `kos_user_read_at_t` | `uint32_t buffer`: an i386 layout | `READ_AT` not offered on x86-64 (a 64-bit record when a program needs it) |
| Kernel `new`/`delete` | i386 `delete` is a no-op | the x86-64 heap (`heap64.hpp`, `compat64.cpp`) really frees |
| Persistent formats | FAT32 on disk, `.desktop`, `KOSM` models | unchanged: little-endian, fixed sizes, no pointers |

## Host, IDE and what the x86-64 build does not run

- **Compiled on the host.** The x86-64 kernel and every x86-64 program are
  built with the host's gcc/ld (`-m64`, `elf_x86_64`, freestanding, no SSE),
  as in [arch-profiles.md](arch-profiles.md). The host tests use g++ with
  ASan and UBSan.
- **The IDE.** `ide` and the desktop IDE ([kcc.md](kcc.md)) exist only in
  the i386 build. They compile with `kcc` inside KOs and run the result
  there.
- **KCC emits i386 only.** `kcc` and `kcc-user` write ELF32 i386 code for
  the i386 Ring 3 ABI (`int $0x80`, x87). That is not a valid x86-64
  program, and the x86-64 kernel refuses ELF32.
  - The x86-64 build has no `kcc` target. If called, it says so.
  - An x86-64 backend is a separate target still to do: code generation for
    64-bit registers and the System V-like convention of `crt0_main.S`, the
    `int $0x83` ABI, and ELF64 output with the segments of `sdk/elf64.ld`.
- **What does not run on x86-64 yet:**
  - the i386 desktop (compositor, start menu, `.desktop` files, file
    manager), the browser and the network;
  - audio, the GPU drivers and the hardware inventory;
  - users and login (the session runs as uid 1000);
  - the ES keyboard layout;
  - every i386 program that is not in the table above.

## Tests

- **`heap64_tests`** (host):
  - first fit, merging both ways, growth through the grower;
  - frees of foreign, interior and double pointers refused;
  - 200000 random operations with each block's bytes checked.
- **`files64_tests`** (host), with the real `fat32.cpp` on a volume made by
  `mkfs.fat` and `mtools`, starting at sector 2048 of a larger disk:
  - reading, listing and appending (the 64 KiB limit);
  - `mkdir -p`, rename, remove and the working directory;
  - the write policy; bad user addresses, empty, invalid and too-long paths;
  - the handle limit and loading an EXEC image;
  - a remount, and `fsck.fat -n` at the end.
- **`drivers64_tests`**:
  - the terminal's line editing and queue;
  - application windows: present, events, mouse capture, merged moves,
    stacking, the close box, owners and limits, the overflow event, focus
    lost to the background;
  - `GfxKey` codes and modifiers;
  - every step compared with a full redraw.
- **`apps-test`** (`tools/x64_apps_test.py`) under OVMF, twice: q35 with 4
  vCPUs and pc with 1. It types into the terminal through QMP:
  - the shell's built-ins, an unknown command, and `ls` of `/` and `/bin`;
  - `cat`, `mkdir`, `echo >` and `>>`, `mv`, `rm` and `mkdir -p`;
  - writes refused in `/bin` and `/`, and the error messages;
  - `gfxdemo`: its window and square checked on a screendump, the square
    moved by a held arrow, closed by Esc and then by its close box;
  - `exit`, after which the kernel starts the shell again;
  - after QEMU: the files are on the partition (mtools), `fsck.fat` is
    clean, and every sector outside KOS64DATA is unchanged.
