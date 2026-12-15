# Desktop applications

The **A** button of the taskbar opens the application menu, above the
button. One click (or the arrows and Enter) opens an entry; a letter jumps
to the next entry that starts with it. Esc, a click outside the menu or
**A** again closes it.

## Entries

Each file in `/usr/share/desktop` is one entry (`disk/usr/share/desktop` in
the repository). The menu reads them each time it opens, so a new file shows
up without rebooting.

```
[Desktop Entry]
Name=Top
Comment=CPU per core and processes
Exec=/bin/top.elf
Terminal=true
X-KOS-Priority=25
X-KOS-Autostart=false
```

| Key | Meaning |
| --- | --- |
| `Name` | text of the entry |
| `Comment` | second line, under the name |
| `Exec` | a program with its arguments, or `builtin:NAME` |
| `Terminal` | `true` (default): run the program in a new terminal window, as if typed there. `false`: start it in the background without a terminal |
| `X-KOS-Priority` | order in the menu (lower first, then by name) |
| `X-KOS-Autostart` | `true`: start it after login |

KOs programs print to a terminal and read its keys, so they need
`Terminal=true`; without a terminal their output is not shown.
A program with a window of its own (`<kos/gfx.h>`) needs no terminal: the
Music Player (`player.desktop`) uses `Terminal=false`.

`builtin:` opens a window of the desktop itself:

| Exec | Window |
| --- | --- |
| `builtin:terminal` | a new shell |
| `builtin:files` | File Browser |
| `builtin:ide` | the IDE (see kcc.md) |
| `builtin:processes` | System Process Monitor |
| `builtin:hardware` | System Hardware Info |

A window that is already open is brought to the front; one that was closed
is opened again.

## System Process Monitor

The process monitor window (`builtin:processes`) shows one meter per CPU,
memory and kernel heap use, and every thread with its state, priority, the
core it runs on, its CPU share (of one CPU, as in `top`), CPU time, stack and
disk I/O. It is refreshed every second.

- Click a row, or use the arrows, PgUp/PgDn and Home/End, to select a
  thread. Click a column header to sort by it; click it again to reverse.
  P, T and N sort by CPU, time and name.
- **End** (Del or K) asks first; Y or Enter confirms. **Stop** (S) and
  **Resume** (C) suspend and continue a thread; **Priority +/-** (`+`/`-`)
  change its priority between High and Low.
- Threads the system needs (main, idle, keyboard, timer) are refused, as in
  `top`. Ending a shell that runs a program frees that program's memory
  (see [processes.md](processes.md)); its terminal window stays open but no
  longer answers.
