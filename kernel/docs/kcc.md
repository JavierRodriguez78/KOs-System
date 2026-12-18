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

## The desktop IDE

On the desktop, **A → IDE (C)** opens the same tools in a
window, and clicking a `.c`, `.h` or `.txt` file twice in the File Browser
opens it there. It has a toolbar (New, Open, Save, Compile, Run, Args,
Help), line numbers, C colours and a status bar with the line and column;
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
mode, open a C, header or text file directly, or choose **New**.

```ini
format=1
name=Faro de Bruma
author=Javier Rodríguez
entry=faro.c
output=faro.elf
run.cwd=.
tree.dir=faro-src
asset=faro-art.bmp
```

- Required: `format`, `name`, `entry` (.c), `output` (.elf) and `run.cwd`.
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
  `thread_create`, `thread_join`;
- graphics: windows with `<kos/gfx.h>` ([graphics API](gfx_api.md)) and
  the 3D renderer of `<kos/gfx3d.h>` ([3D renderer](gfx3d.md)), with the
  same names as for gcc programs. They need the desktop; see
  `/home/examples/ventana.c` and `cubo.c`. No floating point here either:
  write `KOS_FX_RATIO(1, 2)` for 0.5.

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

### Crear un proyecto desde el IDE

**New** abre **New Project**. Indica el nombre de la carpeta/proyecto, el
autor (opcional), una carpeta existente bajo `/home` y el nombre del
ejecutable `.elf`. **Create** prepara `project.kcc` y `main.c` en la nueva
carpeta y abre `main.c` con su árbol. `run.cwd=.` mantiene la ejecución
en la carpeta del proyecto. El disco debe ser FAT32 y permitir escritura.

**Cancel**, **Esc** y la **X** no crean nada. No se reemplaza una carpeta
existente; si hay texto sin guardar, el IDE conserva su confirmación al
crear. El IDE tampoco publica una carpeta incompleta: prepara los dos
archivos primero y después publica el directorio con un renombrado local.

Clic derecho en el **editor**: guardar, compilar, ejecutar, buscar, cortar
línea, pegar o abrir un archivo nuevo sin proyecto. Clic derecho en el
**árbol**: abrir/expandir/ver detalles, copiar la ruta, refrescar, compilar
o ejecutar el proyecto. Se puede seleccionar con el ratón o con las
flechas y Enter, y cerrar con Esc.

La prueba `cmake --build build --target ide-project-wizard-test` usa QEMU
y una copia desechable del disco para comprobar cancelación, colisión,
persistencia del proyecto y ejecución desde su menú contextual.

En el IDE de texto (`ide`), **F4** abre **IDE actions**. Elige **New project**
con las flechas y Enter, rellena los mismos cuatro campos y confirma con
`y`. **Esc** cancela. El resultado usa el mismo formato y la misma creación
segura sobre FAT32 que el IDE gráfico. También puedes abrir un proyecto con
`ide "/home/mi proyecto/project.kcc"` o con F3, y compilar/ejecutar con F5/F9.
F9 usa `run.cwd` y los `run.arg` del manifiesto. El IDE vuelve al directorio
anterior después de cada operación.

La prueba `cmake --build build --target text-ide-project-test` arranca KOs
en modo texto y usa el teclado real en QEMU para comprobar el asistente,
la protección de carpetas existentes, F9 y la reapertura del proyecto.

## Piloto: proyectos de consola en Ring 3

Para activar el compilador aislado en cualquiera de los dos IDE, guarda
este manifiesto bajo tu carpeta FAT32 /home/users/<UID>, por ejemplo en
/home/users/0/demo/project.kcc si has iniciado sesión como root. La carpeta
del UID debe existir.

    format=1
    name=Demo aislada
    target=ring3
    entry=main.c
    output=demo.uelf
    run.cwd=.
    run.arg=hola

Y un archivo main.c en el mismo directorio:

    #include <stdio.h>
    int main(int argc, char **argv) {
        puts(argc > 1 ? argv[1] : "hola");
        return 37;
    }

**F5** compila en un proceso Ring 3 separado; el IDE conserva el manifiesto,
el árbol y su panel de diagnósticos. **F8** navega a los errores del proyecto,
incluidos los que aparecen en cabeceras. **F9** vuelve a compilar, pasa los
argumentos, ejecuta el resultado en Ring 3 y muestra su código de salida.

El compilador integrado usa las llamadas de Ring 3 para leer fuentes y
capturar diagnósticos. Solo recibe permiso para publicar el .uelf elegido
dentro de la carpeta de su UID. El kernel verifica la marca y la estructura
del ELF antes de publicarlo; no sobrescribe un archivo existente que no
esté marcado como salida de KCC. No se convierte un binario antiguo
cambiándole la extensión. El cargador legado rechaza los ELF marcados y el
IDE no reintenta un fallo en Ring 0.

Los manifiestos sin target siguen usando el compilador legado y .elf.
La plantilla del asistente de proyectos sigue siendo legada; para este
piloto configura el manifiesto como arriba. El runtime aislado de texto
solo ofrece puts y putchar a través de stdio.h; no expone printf ni las
APIs de gráficos, audio o la biblioteca legada. El ejecutable de salida
tiene un límite de 64 KiB. Faro completo queda pendiente de la API
gráfica aislada (#111).

    cmake -S . -B /tmp/kos-kcc-user
    cmake --build /tmp/kos-kcc-user --target ring3-kcc-ide-test
    cmake -S . -B /tmp/kos-kcc-gui -DKOS_RING3_KCC_TEST=ON
    cmake --build /tmp/kos-kcc-gui --target ring3-kcc-graphics-test

Ambas pruebas usan copias desechables del disco de QEMU.
