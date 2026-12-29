# kcc: the C compiler of KOs

`kcc` (`/bin/KCC.ELF`) compiles C programs inside KOs and writes a KOs
executable (ELF32, i386) that the shell runs by path. It comes in two builds
of the same source, `application/kcc.c`:

- **`kcc`** writes `.elf` programs that run in Ring 0, from the **LEGACY**
  boot entry. No floating point or `long long` there.
- **`kcc-user`** runs isolated in Ring 3 and writes `.uelf` programs that run
  isolated in Ring 3, the default (protected) mode. It has `float`, `double`
  and `long long`, a full C runtime, windows, sound and the 3D renderer:
  see [Ring 3 programs](#ring-3-programs-kcc-user). The game
  [Ceniza](ceniza.md) is built with it.

```
cd /home/examples
kcc hola.c            # writes hola.elf next to the source
./hola uno dos        # ./NAME runs NAME or NAME.elf from the current directory
kcc -o /home/juego.elf main.c util.c
```

Options: `-o OUT` output file, `-D NAME[=VAL]` define a macro, `-v` show
sizes, `-h` help. Several source files can be given; they are compiled as one
translation unit.

## The IDE

`ide` (`/bin/IDE.ELF`) is a full-screen editor to write, compile and run
programs without leaving it. It works in the desktop terminal and in text mode.

```
ide hola.c      # opens (or creates) hola.c
ide             # a new program from a template; F2 or F9 asks for its name
```

| Key | Action |
| --- | --- |
| F1 | help |
| F4 | **IDE actions** menu (New project) |
| F2, Ctrl+S | save |
| F3, Ctrl+O | open another file |
| F5 | compile (`kcc -o NAME.elf NAME.c`); errors show in a panel and the cursor jumps to the line and column of the first one |
| F8 | go to the next error |
| F9 | compile if needed, then run the program full screen; a key brings back the editor |
| F6 | arguments passed to the program by F9 |
| Ctrl+F, F7/Ctrl+N | find, find next |
| Ctrl+G | go to a line |
| Ctrl+Z | undo |
| Ctrl+K, Ctrl+U | cut the line (repeat to cut several), paste |
| Esc | close the output panel |
| F10, Ctrl+Q | quit (asks to save changes) |

The editor colours C syntax, indents new lines automatically (one more level
after `{`, one less when typing `}`) and turns tabs into spaces.

### Projects in the text IDE

In the protected VGA console, use `ide` or `ide path/to/project.kcc` (quote
paths that contain spaces). The editor is a trusted built-in frontend, like
the graphical editor: it never loads `/bin/ide.elf` in protected mode.
F4 creates a `target=ring3` project under your private home; F5 and F9 launch
`kcc-user` and the resulting `.uelf` as separate Ring 3 processes. F8 opens
the source location of the diagnostic. The editor can read files in your
own folder and `/home/examples`, but can only write in your private
folder, even as root. The legacy editor is still available in LEGACY mode.


`ide` also opens a project manifest (see
[the format below](#opening-a-kcc-project-in-the-desktop-ide)):
`ide "/home/my project/project.kcc"`, or F3 on a `.kcc` file. F5 compiles the
project's `entry` and F9 runs its `output` in `run.cwd` with the manifest's
`run.arg` values. The IDE goes back to the previous directory after each
build or run.

**F4** opens **IDE actions**. Choose **New project** with the arrows and
Enter, fill in the same four fields as the desktop wizard
([Creating a project](#creating-a-project-from-the-ide)) and confirm with
`y`; **Esc** cancels. The result has the same format and the same safe
creation on FAT32 as in the desktop IDE.

`cmake --build build --target text-ide-project-test` boots KOs in text mode
and types on the real keyboard in QEMU to check the wizard, the protection of
existing folders, F9 and reopening the project.

## The desktop IDE

On the desktop, **A → IDE (C)** opens the same tools in a
window, and clicking a `.c`, `.h`, `.txt` or `.kcc` file twice in the File
Browser opens it there. It has a toolbar (New, Open, Save, Compile, Run, Args,
Help, Tree), line numbers, C colours and a status bar with the line and column;
a click places the cursor, a click on the scrollbar moves a page.

- **Compile (F5)** saves the file and runs kcc in the background, so the
  desktop keeps working. The result fills a panel under the text: green when
  it built, red with kcc's messages when not. The line of the first error is
  marked in red and the cursor goes to it; clicking a message (or F8) goes
  to its error.
- **Run (F9)** compiles if the text changed, then runs the program in a
  terminal window, in the folder of the source (`cd /home`, then
  `/home/hola.elf`), so it can read the keyboard. The same terminal is used
  again while it is open and idle.
- **New** opens the New Project wizard ([below](#creating-a-project-from-the-ide)).
  For a single file, choose **New file (standalone)** in the editor's
  right-click menu.
- A new program has no name until it is saved: Save or Run asks for one
  (relative names go to `/home`). It cannot be saved in `/bin`.
- The keys of the terminal `ide` work too (Ctrl+S, Ctrl+O, Ctrl+F, F7,
  Ctrl+G, Ctrl+Z, Ctrl+K, Ctrl+U, F6, F8, Esc). Closing the window keeps
  the text: opening the IDE again shows it as it was.

Every program runs in its own memory (see `docs/processes.md`): a build runs
while programs keep running in the terminals.


### Opening a KCC project in the desktop IDE

Double-click **FARO.KCC** under **/home/examples** in the file browser, or
open **/home/examples/faro.kcc** with **Open (Ctrl+O)** in the desktop IDE.
The IDE shows **Faro de Bruma** and loads the C file listed as the entry point
without compiling or launching it. An invalid manifest or an unreadable entry
leaves the previous project and document in place. To return to single-file
mode, open a C, header or text file directly, or choose **New file
(standalone)** in the editor's right-click menu.

```ini
format=1
name=Faro de Bruma
author=Javier Rodríguez
entry=faro.c
output=faro.uelf
run.cwd=.
target=ring3
tree.dir=faro-src
asset=faro-art.bmp
```

Faro uses the protected target: F5 builds `faro.uelf` in your private
home for this shared example; F9 runs it with `run.cwd` relative to the project,
so the game can read its own `faro-art.bmp`.

- Required: `format`, `name`, `entry` (.c), `output` (.uelf for
  `target=ring3`, otherwise .elf) and `run.cwd`.
  Optional: `author`. Repeat `tree.dir`, `asset` and `run.arg` up to eight
  times each. Every other field must occur at most once.
- Use LF or CRLF and one `key=value` per line. Blank lines and lines that
  start with `#` after trimming are ignored. Spaces around the key and at the
  ends of the value are ignored. The manifest is limited to 4,096 bytes;
  names, authors and individual arguments to 63 bytes each.
- Project paths are relative to the manifest directory. Format 1 accepts
  UTF-8 VFAT names with spaces and accents without changing existing
  8.3 projects. Use the actual file names (or their existing 8.3 aliases).
  Resolved paths are limited to 127 bytes by the IDE and working-directory
  buffer. Absolute paths, backslashes, empty components and `.`/`..` in
  manifest paths are rejected. The exception is `run.cwd=.`, which means
  the project directory.
- Use double quotes around a source include such as
  `#include "fuentes de edición/calcular.h"`. Includes are relative to the
  file that refers to them. In project builds, `../` may reach another
  directory inside the project, but cannot leave its root. Absolute quoted
  includes are rejected in project builds. The compiler rejects paths
  longer than its 159-byte file I/O limit instead of opening a truncated path.
- The left **Project** pane shows the manifest, entry, declared directories and
  assets. Expand a directory to load its children; the view keeps at most 128
  entries and eight levels and marks the pane if entries reach those limits.
  **Tree (F4)** hides or shows it; a narrow window hides it until widened.
- Click to select, then click again to open (the +/- marker toggles a folder
  immediately). With the tree focused, use arrows, Home/End, Page Up/Down,
  and Enter. Esc or Tab returns focus to the editor. Clicking the tree's
  scrollbar pages it without moving the editor. Text files open in the same
  document slot, with the usual save/discard/cancel prompt. Binary assets
  show their name and size in the status bar without replacing the document.
- With a project open, **F5** saves the active document if modified and
  compiles only `entry` into `output` in the background. For example, with
  `faro-src/game/sim.c` open, it still compiles `faro.c`.
- **F9** always rebuilds a project, so it sees edits to included files.
  It only launches the configured ELF after a successful compilation,
  in `run.cwd`. If you leave the project during a build, that build can
  finish, but it no longer launches a program from the previous project.
- Each `run.arg` is one argument, including any interior spaces; literal
  double quotes and tabs are not supported. The assembled run command must
  fit in 127 bytes and the compile command in 254 bytes; longer commands are
  rejected, not truncated. F6 still applies only to standalone files.
- Reopen the manifest after saving it to load the new settings. Faro
  looks for `faro-art.bmp` in the working directory first and uses
  `/home/examples/faro-art.bmp` as a fallback for existing launches.
- Click a diagnostic (or its source excerpt) or press **F8** to open its
  file at the reported line and column. The output panel stays open while
  browsing project files. If the editor has unsaved changes, choose
  save, discard or cancel before switching files. Diagnostics outside
  the project, or pointing at a missing or unreadable file, remain in
  the output without replacing the open document.

### Creating a project from the IDE

**New** opens **New Project**. Give the project (and folder) name, the
author (optional), an existing folder under `/home` and the name of the
`.elf` executable. **Create** writes `project.kcc` and `main.c` in the new
folder and opens `main.c` with its tree. `run.cwd=.` runs the program in the
project folder. The disk must be FAT32 and writable.

**Cancel**, **Esc** and the window's **X** create nothing. An existing folder
is never replaced, and unsaved text gets the usual save prompt first. The IDE
never leaves a half-made folder: it writes both files first and then
publishes the directory with a local rename.

Right-click in the **editor**: save, compile, run, find, cut line, paste, or
open a new file without a project. Right-click in the **tree**:
open/expand/details, copy the path, refresh, compile or run the project.
Choose with the mouse or with the arrows and Enter; Esc closes the menu.

`cmake --build build --target ide-project-wizard-test` uses QEMU and a
throwaway copy of the disk to check cancelling, a name collision, that the
project persists, and running it from its context menu.

Run the standalone parser test from the repository root:

```sh
g++ -std=c++20 -Wall -Wextra -Werror -Ikernel/include \
  kernel/src/ui/kcc_project.cpp kernel/tests/kcc_project/test_kcc_project.cpp \
  -o /tmp/test-kcc-project
/tmp/test-kcc-project
```


Run the tree model tests (lazy visibility, case-insensitive paths and bounds):

```sh
g++ -std=c++20 -Wall -Wextra -Werror -Ikernel/include \
  kernel/src/ui/kcc_project.cpp kernel/src/ui/kcc_tree.cpp \
  kernel/tests/kcc_project/test_kcc_tree.cpp -o /tmp/test-kcc-tree
/tmp/test-kcc-tree
```

Run the diagnostic parser tests (paths, severities, caret columns and scope):

```sh
g++ -std=c++20 -Wall -Wextra -Werror -Ikernel/include \
  kernel/src/ui/kcc_diagnostic.cpp kernel/tests/kcc_project/test_kcc_diagnostic.cpp \
  -o /tmp/test-kcc-diagnostic
/tmp/test-kcc-diagnostic
```

### Test project diagnostics in QEMU

Use a disposable disk or QEMU snapshot, not an existing persistent disk.
Open `/home/examples/faro.kcc`, expand `faro-src/GAME` and open `SIM.C`.
In the declaration of `faro_game_reset`, replace `void` with `zvoid` and
press F5 to save and compile. Open `faro.c` from the tree: the output should
stay visible. Click the error to return to the exact location in `SIM.C`.
Open `faro.c` again and verify the same jump with F8. Restore the original
type and press F9; Faro should open its textured menu. Esc exits the game;
the IDE remains open. Repeat with a syntax error in a header (for example
in a typedef in `GAME.H`); the diagnostic should open the header, not the
entry point. Finally, open and run `/home/examples/hola.c` as a standalone
file.

Verification (#72): on disposable QEMU disks, both click and F8 selected
SIM.C at line 16 and F8 opened GAME.H at line 6. Cancel preserved unsaved
text; discard switched files. After the fix, F9 opened Faro's textured menu,
and the standalone hello program still ran. A separate test selected an
include warning at line 1, column 11 and kept an out-of-project diagnostic
visible without opening the external header.

### Test VFAT projects in QEMU

From a build made with `KOS_VFAT_READ_TEST=ON`, run
`python3 tools/vfat_kcc_test.py /tmp/kos-vfat-probe/mykernel.iso`.
It runs both a short-name and a VFAT Faro project, including F5/F8/F9,
and edits the same long-path header again after reboot. See
[the full VFAT round-trip](vfat.md#ida-y-vuelta-de-faro-126) for the matrix,
isolated Windows procedure, and verification limits.

## Programs that start programs

The API call `run` (slot 31; `kos_run()` in `lib/libc/stdio.h`, `system()` in
programs built by kcc) runs a command line like the shell does and returns to
the caller with the exit code:

```c
int code = system("./otro 1 2");   /* in a kcc program */
```

Every program is linked at the same address, but each one gets its own
address space, so the caller's memory stays as it is while the other program
runs; the other program's memory is freed when it ends. The caller cannot be
seen from the program it started: `run` collects the program's output in a
kernel buffer and copies it to the caller's buffer afterwards (the IDE uses
that to show kcc's messages). A caller running on a stack in its own memory
(kcc does) is moved to a kernel stack for the call. The caller's arguments
and working directory are kept.

## /bin belongs to the system

`/bin` only holds the system's programs. Nothing user-made can be written
there:

- `kcc` refuses an output path under `/bin` (and never picks one by default).
- The kernel's `writefile` and `remove` calls (API table slots 29 and 30)
  return -2 for any path under `/bin`, so no program can bypass the rule.
- `rm` uses the same `remove` call and explains the refusal.
- The IDE cannot save sources there either.

## Running programs

Both shells (desktop terminal and text mode) resolve a command like this
(`kos::sys::ReadProgram`):

- a bare name (`ls`) is looked up as `/bin/<name>.elf`;
- a name with a `/` (`./hola`, `../x`, `/home/a.elf`) is resolved against the
  current directory, first as given, then with `.elf` appended.

Programs are linked at 0x01000000 and must end below 0x02000000, where the
kernel heap starts: that 16 MiB region is private to each program, and the
ELF loader refuses larger ones. (The read-only page of file headers the linker
puts at 0x00FFF000 is not loaded.) The file itself must be
under 256 KB (the load buffer each run allocates). Keys typed before a program
starts are discarded, so input typed during a long compilation does not leak
into the next program. Every terminal has its own key queue: a program only
reads the keys typed in its own terminal, and programs in other terminals keep
running meanwhile.

## The language

kcc implements most of C89 with common C99 additions:

- types: `char`, `short`, `int`, `long` (32 bits), `unsigned`, pointers,
  arrays (also multidimensional), `struct`, `union`, `enum`, `typedef`,
  function pointers;
- statements: `if`, `while`, `do`, `for` (with declarations), `switch`,
  `break`, `continue`, `goto`, labels;
- declarations anywhere in a block, `static` locals, initializers with nested
  braces, designator-free struct/array initializers, string initializers;
- variadic functions (`...`, `va_list`, `va_start`, `va_arg`, `va_end`);
- preprocessor: `#include "file"`, `#define` (object and function-like,
  `__VA_ARGS__`, `#`), `#undef`, `#if/#ifdef/#ifndef/#elif/#else/#endif`,
  `defined`, `#error`, `__FILE__`, `__LINE__`, `__KOS__`. Only `kcc-user`
  defines `__KOS_RING3__` for code that needs the protected runtime.

`kcc-user` also has `float`, `double` and `long long` (64 bits, with
`<math.h>`). Not supported: bit-fields, `##` token pasting, designated
initializers (`.x = 1`), compound literals and inline assembly, nor (in the
Ring 0 `kcc`) floating point and `long long`.
Errors point at the line and column:

```
/home/e.c:2: error: expected ';' after this
      int x = 5
               ^
```

## Standard library

`#include <stdio.h>`, `<stdlib.h>`, `<string.h>`, `<ctype.h>`, `<time.h>`,
`<stdarg.h>`, ... are accepted; the whole library is always available because
kcc compiles its runtime (`application/kcc_rt.c`, embedded in `kcc.elf`) ahead
of every program. A function defined by the program replaces the runtime's
version of the same name.

- stdio: `printf` family (`%d %i %u %x %X %o %c %s %p %%`, flags, width,
  precision), `scanf`/`sscanf`/`fscanf`, `getchar`, `fgets`, `puts`, files
  (`fopen` with `r`, `w`, `a`, `fread`, `fwrite`, `fprintf`, `fgets`, `fseek`,
  `ftell`, `fclose`), `remove`, `rename`;
- stdlib: `malloc`, `calloc`, `realloc`, `free` (2 MiB heap per program),
  `atoi`, `strtol`, `strtoul`, `abs`, `rand`, `srand`, `qsort`, `bsearch`,
  `exit`, `abort`;
- string and ctype: the usual `str*`, `mem*` and `is*`/`to*` functions;
- time: `time`, `clock` (ms), `sleep`, `usleep`, `sleep_ms`;
- KOs extras: `kbhit`, `getch`, `clear_screen`, `set_color`, `cpu_count`,
  `thread_create`, `thread_join`;
- graphics: windows with `<kos/gfx.h>` ([graphics API](gfx_api.md)) and
  the 3D renderer of `<kos/gfx3d.h>` ([3D renderer](gfx3d.md)), with the
  same names as for gcc programs. They need the desktop; see
  `/home/examples/ventana.c` and `cubo.c`. No floating point in the Ring 0
  `kcc`: write `KOS_FX_RATIO(1, 2)` for 0.5.

This section is the Ring 0 `kcc`'s library; Ring 3 programs have
[their own](#what-a-ring-3-program-has).

## How it works

`kcc` is a single-pass compiler: the parser emits x86 machine code directly
(value in `eax`, intermediates on the stack, cdecl calls), resolves
relocations itself and writes one `PT_LOAD` segment (code, data, bss) at
0x01000000. A small entry stub saves the registers and the stack pointer, so
`exit()` can return to the shell from any depth. `kcc` runs on its own 512 KiB
stack and keeps every table in static pools (about 12 MiB of bss).

## Building

`kcc.elf` is built by CMake with the other apps (`make apps` / `make iso`):
`kcc.c` is compiled like any app, and `kcc_rt.c` is turned into an object with
`ld -r -b binary` and linked in as `_binary_kcc_rt_c_start/_end`. The examples
in `disk/home/examples` are copied to `/home/examples` when `disk.img` is
created.

## Ring 3 programs (kcc-user)

A project whose manifest says `target=ring3` is built by `kcc-user` (installed as `/bin/kcc-user.uelf`) and run
isolated in Ring 3, each program in its own address space
([Ring 3 contract](ring3.md), [system calls](user_syscall_abi.md)):

    format=1
    name=Isolated demo
    target=ring3
    entry=main.c
    output=demo.uelf
    run.cwd=.
    run.arg=hello

with, in the same folder:

    #include <stdio.h>
    int main(int argc, char **argv) {
        printf("%s, %d arguments\n", argc > 1 ? argv[1] : "hello", argc - 1);
        return 37;
    }

Keep it under your folder `/home/users/<UID>` (it must exist; root is UID 0).
**F5** compiles in a separate Ring 3 process; the IDE keeps the manifest,
the tree and its diagnostics panel. **F8** walks the project's errors,
including those in headers. **F9** compiles again, passes the arguments,
runs the result in Ring 3 and shows its exit code. **Ctrl+C** in its terminal
stops a program; it has no time limit otherwise.

The installed compiler carries the existing runtime and SDK headers inside
its ELF; no writable SDK or legacy executable supplies privileged code.
Both the short name and exact path use the same verified file. Missing or
mismatched files fail closed and the IDE reports the build failure.
`kcc-user` may only publish its `.uelf` inside the user's folder. The kernel
checks the ELF's mark and structure before publishing it, and does not
overwrite an existing file that is not marked as KCC output. Renaming an old
binary does not convert it. The legacy loader rejects marked ELFs, and the IDE
does not retry a failure in Ring 0. Projects under `/home/examples` are shared:
their `.uelf` goes to `/home/users/<UID>/` under the output's name, and runs
from there. From a terminal:

    cd /home/examples/ceniza
    /bin/kcc-user.uelf --project -o /home/users/0/ceniza.uelf ./ceniza.c
    run-kcc-user /home/users/0/ceniza.uelf --bench

Manifests without a target keep using the Ring 0 compiler and `.elf`, from
the LEGACY entry; in protected mode the graphical wizard writes `target=ring3`
projects ([protected mode](ring3.md#modo-protegido-por-defecto-113)). Two QEMU
tests use throwaway copies of the disk:

    cmake -S . -B /tmp/kos-kcc-user
    cmake --build /tmp/kos-kcc-user --target ring3-kcc-ide-test ring3-kcc-bin-test
    cmake -S . -B /tmp/kos-kcc-gui -DKOS_RING3_KCC_TEST=ON
    cmake --build /tmp/kos-kcc-gui --target ring3-kcc-graphics-test

### What a Ring 3 program has

The runtime (`application/kcc_urt.c`) is compiled ahead of every program and
talks to the kernel only through the Ring 3 calls.

A program started from the foreground of either shell (e.g. `./adivina.uelf`)
receives printable keys and Ctrl+C from that session only, and writes to that
same session as it runs. The compiler, captured output and IDE/queued launches
do not borrow interactive keyboard input. Compile the console examples in
`/home/examples` and run them from your own folder; see `LEEME.txt`.

The runtime provides:

- the usual standard headers (`stdio.h`, `stdlib.h`, `string.h`, `ctype.h`,
  `stdint.h`, `stdbool.h`, `limits.h`, `time.h`, `assert.h`, `math.h`,
  `float.h`, ...);
- stdio: `printf` and family with `%f %e %g` and `%lld`, files (`fopen` to
  read, or to add to the end: Ring 3 cannot truncate, so `"w"` appends too;
  `fread`, `fwrite`, `fgets`, `fseek`, `ftell`), `getchar`;
- stdlib: `malloc`, `calloc`, `realloc`, `free`, `strtol`, `strtoll`,
  `strtod`, `atof`, `qsort`, `bsearch`, `rand`, `exit`, `atexit`;
- math: `sqrt`, `sin`, `cos`, `tan`, `atan2`, `floor`, `ceil`, `round`,
  `fmod`, `exp`, `log`, `pow`, and their `f` versions;
- time: `clock`, `time`, `sleep`, `usleep`, `sleep_ms`, `kos_uptime_us`;
- `<kos/gfx.h>`: a window of up to 320x240 with keys and mouse
  ([graphics API](gfx_api.md));
- `<kos/audio.h>`: an S16LE stereo 48 kHz stream ([audio API](audio_api.md));
- `<kos/hw_inventory.h>`: the read-only hardware inventory, one record per
  call ([inventory](hwinfo-inventory.md)); serial numbers and UUIDs only
  for root with an explicit request;
- `<kos/gfx3d.h>`: the [3D renderer](gfx3d.md). `kcc-user` carries the
  sources of libgfx3d and compiles them with any program that includes it,
  so it draws on the CPU, in the program's own memory. With
  `KOS_G3D_FLAG_DEVICE_PIXELS` the GPU draws instead when there is one
  ([frames that stay in the device](gfx3d.md#frames-that-stay-in-the-device)).

There are no threads. The program file can be up to 2 MiB, and with its
variables it can use the whole private window from 0x01000000 to 0x02000000
except the 64 KiB stack at its top.

### Code generation

`kcc` emits code as it parses, with no intermediate form, but a function is
compiled twice. The first pass counts how often each local is used (weighted
by loop depth) and where it lives; the second keeps the busiest `int` and
pointer locals in `ebx`, `esi` and `edi`, two locals sharing a register when
their lives do not overlap. On top of that:

- operands straight from memory, constants and registers (`add eax,[x]`,
  `cmp ebx,[n]`, `mov dword [ecx+esi*4],imm`), including array elements
  `[base + index*scale + disp]` whose base is worked out into `ecx`;
- conditions as jumps (`&&`, `||`, `!`, `?:` and comparisons, `long long`
  and floating ones included), no 0/1 value in between;
- statements whose value is not used go straight to memory (`x += y`,
  `a[i] = 0`, `fstp` to a float);
- a value just stored is not loaded again;
- small functions (declarations, expressions, `if`s and one `return`, also
  with a local `union`) are inlined; an argument that is a variable or a
  constant, or is used once, takes the place of its parameter;
- the x87: operands in memory, both sides of a floating operation kept on
  its stack, `float` to `double` without a store when exact, and conversions
  to integers with control words worked out once at start;
- `long long`: memory and constant operands, shifts by constants, 32×32→64
  multiplications, and one division routine for the whole program.

With all of it Ceniza's bench runs about 3.5 times as fast as with the first
code generator (65 to about 250 frames a second on the build machine; about
10 in QEMU without KVM, where the x87 is emulated).

Two options help to measure: `-M` lists the address of every function (to
read a fault address or a profile) and `-P` counts the calls of every
function (with `-M`, the address of each counter).

### Testing kcc on the build machine

`kernel/tests/kcc/` builds kcc-user for Linux (`KCC_HOST_IO`) and runs what
it writes with `uelf_run`, a 64-bit program that jumps into the 32-bit code
and serves `int 0x83` itself: files, the console, windows (frames saved as
PPM with `--frames DIR`), audio (`--wav FILE`), the clock. It can also count
the program's instructions (`--event HEX` for another hardware event),
profile it (`--profile FILE`) and single-step it over some frames to count
every instruction (`--trace FILE --trace-frames N`). Its options go before
the program: `uelf_run [--root DIR] [--cwd DIR] [--frames DIR] [--wav FILE]
[--close-after N] ... PROGRAM ARGS`.

    R=kernel
    gcc -c -Wa,-I$R $R/application/kcc_urt_files.S -o files.o
    gcc -O1 -no-pie -fno-pie -DKOS_KCC_USER_COMPILER -DKCC_HOST_IO='"../tests/kcc/kcc_host_io.h"' \
        -I$R/include $R/application/kcc.c files.o -o kcc
    gcc -O1 -I$R/include $R/tests/kcc/uelf_run.c -o uelf_run
    ./kcc -o codegen.uelf $R/tests/kcc/cases/codegen.c && ./uelf_run codegen.uelf

Each case in `cases/` prints its results, which must match the same file
built with gcc: `floats.c`, `longs.c`, `structs.c`, `libc.c` (exit code 3)
and `codegen.c`, the code generator's paths one by one.
