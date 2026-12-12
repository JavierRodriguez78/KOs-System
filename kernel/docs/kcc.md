# kcc: the C compiler of KOs

`kcc` (`/bin/KCC.ELF`) compiles C programs inside KOs and writes a KOs
executable (ELF32, i386) that the shell runs by path.

```
cd /home/examples
kcc hola.c            # writes hola.elf next to the source
./hola uno dos        # ./NAME runs NAME or NAME.elf from the current directory
kcc -o /home/juego.elf main.c util.c
```

Options: `-o OUT` output file, `-D NAME[=VAL]` define a macro, `-v` show
sizes, `-h` help. Several source files can be given; they are compiled as one
translation unit.

## /bin belongs to the system

`/bin` only holds the system's programs. Nothing user-made can be written
there:

- `kcc` refuses an output path under `/bin` (and never picks one by default).
- The kernel's `writefile` and `remove` calls (API table slots 29 and 30)
  return -2 for any path under `/bin`, so no program can bypass the rule.
- `rm` uses the same `remove` call and explains the refusal.

## Running programs

Both shells (desktop terminal and text mode) resolve a command like this
(`kos::sys::ReadProgram`):

- a bare name (`ls`) is looked up as `/bin/<name>.elf`;
- a name with a `/` (`./hola`, `../x`, `/home/a.elf`) is resolved against the
  current directory, first as given, then with `.elf` appended.

Programs are linked at 0x01000000 and must end below 0x02000000, where the
kernel heap starts; the ELF loader refuses larger ones. The file itself must be
under 256 KB (the shells' load buffer). Keys typed before a program starts are
discarded, so input typed during a long compilation does not leak into the
next program.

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
  `defined`, `#error`, `__FILE__`, `__LINE__`, `__KOS__`.

Not supported: floating point (`float`/`double`), `long long`, bit-fields,
`##` token pasting, designated initializers (`.x = 1`), and inline assembly.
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
  `thread_create`, `thread_join`.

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
