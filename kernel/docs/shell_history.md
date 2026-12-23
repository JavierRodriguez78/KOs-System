# Shell history

At the prompt of a shell, **Up** and **Down** walk the command lines run
before, as in most Unix shells. Both shells have it: the desktop's
terminals and the text-mode shell.

- **Up** shows the line run before the one shown; at the oldest it stays.
  The first Up keeps what was being typed.
- **Down** comes back towards the newest. Past the newest it gives back the
  line that was being typed when Up was first pressed.
- **Enter** runs the line shown. It can be edited first (Backspace, typing):
  then it is a new line of its own.
- **The last 50 lines** are kept. Empty lines are not kept, nor a line run
  twice in a row.
- **Each terminal has its own**: a tab or window keeps its lines while it is
  open; a new one starts with none. Nothing is written to the disk.
- Lines the IDE runs in a terminal (a project's program) are not added.
  While a program runs, Up and Down are its keys.

The code: `kernel/include/console/line_history.hpp` (the 50 lines, kept
without locks or allocation, since the line is edited from the keyboard
interrupt), used by `ThreadedShell` (desktop) and `Shell` (text mode). The
terminals' histories are static, one per terminal slot: the kernel's
`delete` does not free memory.

[`tools/shell_history_test.py`](../../tools/shell_history_test.py)
(`cmake --build build --target shell-history-test`) checks it in QEMU, in
text mode (read from the screen, 55 lines to check the limit) and in a
desktop terminal.
