# System log (/var/log) and the logs viewer

## The journal

The kernel's `Logger` (console/logger.hpp) forwards every line to the
JournalService (services/journal_service.cpp), which keeps them in
`/var/log/system.log`:

```
--- KOs boot 2026-12-31 11:51:27 (RTC) ---
[     0.290] NetworkManager: DHCP lease from: 10.0.2.2
--- journal: 3 lines lost (ring full) ---
```

- `log()` may run in any context, interrupt handlers included. It only
  copies the line into a ring of 128 entries, under a spinlock that disables
  interrupts. When the ring is full the oldest line goes, and the file says
  how many were lost.
- `Tick()` runs once a second in the service tick and appends what the
  ring holds in one write. It never touches the disk from an interrupt
  handler (in text mode the timer ISR also runs `TickAll()`).
- Each boot starts with a header that has the RTC time. Every line has the
  uptime in seconds (the PIT tick count, as `neofetch` and the shell use).
- Past 256 KiB, `system.log` becomes `system.old` and a new file starts.
- Lines logged before the service is registered (the first boot stages)
  only go to the serial port. On a read-only disk only a serial line says
  that the journal cannot write.

## logs

`logs` reads the log (its last 400 KiB) and gives each line:

- a **level**, from its words: ERROR (fail, error, panic, fault, cannot,
  denied...), WARN (warn, timeout, missing, disabled, fallback, "no ",
  lost...), else INFO. Words count only at the start of a word, so
  "default" is not a fault;
- a **type**, from the first known word: Kernel, Services, Files, Network,
  Desktop, CPU, Audio, Users, Journal, Other;
- its **boot**: the header it comes after.

The table of words is in `kernel/user/logs_view.c`. The level and type are
guesses from the text, not something the kernel records.

### Views

| Where it runs | What opens |
|---|---|
| A terminal on the graphical desktop, or the System Logs entry | Its own window (maximized) |
| A text console | A kcurses panel |
| `--text`, captured output, or no panel | Plain lines |
| `--summary` | Matching entries per type and level, as text |

The window and the panel show the same thing: a title with the file and the
count, the filters, the list (time, level, type, message; the text found is
marked), the entry chosen in full, and the keys. Tab (or S) switches to the
summary: per type, its errors, warnings and info, with a bar; Enter or a
click lists that type.

| Key | Does |
|---|---|
| Up/Down, PgUp/PgDn, Home/End | Choose an entry (wheel in the window) |
| Left/Right | Scroll long messages |
| / or F | Find text as you type (Enter keeps it, Esc clears it) |
| L | Level: all, warnings and errors, errors |
| E / W | Errors only / warnings and worse (again: all) |
| T | Next type |
| B | Boot: all, the last, the one before... |
| C | Clear the filters (not the boot) |
| O | `system.log` / `system.old` |
| R | Read the file again |
| Q, Esc, Ctrl+C | Close |

In the window the chips (List, Summary, levels, Type, Boot, the find field,
Clear, Reload, the file) and the rows also work with the mouse.

### Command line

```
logs [--text|--summary] [-l info|warn|error] [-t TYPE] [-g TEXT] [-b N|last|all] [--old]
```

`-l` keeps that level and worse; `-t` takes a type's name or its start
(`net`, `desk`); `-g` finds text, case ignored; `-b` a boot. The filters
also start the window or the panel with them set. The plain summary counts
only matching entries; the interactive summary remains an overview of the
selected boot. Reload stages a bounded read and leaves the previous view
unchanged on an I/O failure, a short read or a file that shrinks during the read.
Captured or non-foreground invocations use plain output; the explicit System
Logs desktop launcher requests the interactive view.

Only root can read `/var/log` (the LogRead role, [system-bin](system-bin.md)).

### Tests

- `tools/tests/logs_view_test.c` (host): parsing, levels, types, boots,
  filters, counts and a full book.
- `tools/logs_view_qemu_test.py` (`ring3-logs-view-test`): the panel and
  the window in QEMU, with a known `system.old` on the disk.
