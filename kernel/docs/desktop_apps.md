# Desktop applications

The **A** button of the taskbar opens the application menu, above the
button. Each entry shows the application's picture, the same as its desktop
icon (shrunk to 24 × 24), its name and its `Comment`. One click (or the
arrows and Enter) opens an entry. Esc, a click outside the menu or **A**
again closes it.

### Searching

The field at the top of the menu takes what you type: the list keeps only
the applications whose name or description contains it, ignoring case
(`pla` leaves *Music Player*). The first one left is selected, so Enter
opens it. Backspace deletes a letter. Esc first clears the search, and a
second Esc closes the menu.

### Log out, restart and shut down

Three buttons at the bottom of the menu. Each asks first, in a small menu
above it:

- **Log out** (*Confirm log out*): every window closes. Terminals stop
  their shells; programs with a window of their own get a close request
  and 5 seconds to quit. Then the login window comes back, and signing in
  again opens a new desktop. If a program keeps its window past those
  5 seconds, KOs stays logged in and says *A program did not close*.
  Programs without a window keep running.
- **Restart** and **Shut down**: *Confirm restart* or *Confirm shutdown*.
  Only root may do it; anyone else sees *Root sign-in required*.

The taskbar's right end has the [keyboard's layout](keyboard.md) (ES by
default).

[`tools/start_menu_test.py`](../../tools/start_menu_test.py)
(`cmake --build build --target start-menu-test`) checks all of it in QEMU
with the real mouse and keyboard.

The same programs are on the desktop background as **icons**, in columns at
the left below the widgets. Click one to select it, double-click it to open
it. Windows open to the right of the icons, but can be moved or maximized
over them.

### Moving and sorting the icons

- **Drag** an icon to move it. It follows the pointer once the pointer has
  moved 4 pixels; anything less is still a click. While you drag, an
  outline shows where it will land.
- **Drop it**: the icon lands in the nearest cell of a grid that covers
  the desktop below the widgets. A cell is 88 × 62 pixels. If another
  icon is already in that cell, the two icons trade places.
- **Sort**: a right click on the bare desktop opens a menu with two more
  entries. **Sort icons by name** arranges every icon again in columns, in
  alphabetical order, ignoring case. **Sort icons by type** groups them by
  category (`X-KOS-Category`, else the first of `Categories`), then by
  name. Icons without a category go last.
- **Saving**: each move or sort writes the positions to `/ETC/ICONS.CFG`,
  one `col row name` line per icon, and the next login reads them back.
- **Placement**: an icon keeps its cell while the cell is on the screen and
  free. A new application, or an icon whose cell is gone (for example
  after a smaller screen mode), takes the first free cell, column by
  column. Delete the file to go back to the default order.
- **New windows**: they leave free the columns at the left that hold
  icons, up to the first empty column. An icon dragged to the middle of
  the desktop does not push them aside.

## Entries

Each file in `/usr/share/desktop` is one entry (`disk/usr/share/desktop` in
the repository). The menu reads them each time it opens, so a new file shows
up without rebooting; the desktop icons are read at login and again when the
menu opens. Up to 16 entries are shown.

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
| `Icon` | picture on the desktop, drawn by the kernel (`ui/desktop_icons.cpp`), not a file: `terminal`, `files`, `ide`, `process`, `top`, `hardware`, `report`, `player`, `browser` or `clock`, with or without an extension. Any other value, or none, shows the first letter of the name |
| `Terminal` | `true` (default): run the program in a new terminal window, as if typed there. `false`: start it in the background without a terminal |
| `X-KOS-Priority` | order in the menu and on the desktop (lower first, then by name) |
| `X-KOS-Category` | the type that **Sort icons by type** groups by: `System`, `Development`, `Internet`, `Multimedia`… |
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
| `builtin:hardware` | System Hardware Info ([Hardware tab](hwinfo-system-info.md)) |
| `builtin:player` | Launch Music Player as an isolated app, without a new terminal |

Existing protected installations with `Exec=/bin/player.elf` are mapped
by exact name to the isolated player. They do not execute the old binary.
The explicit legacy boot option still supports the old player.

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


## File Browser

The navigation bar at the top has, from left to right:

| Button | Does |
|---|---|
| Back, Forward | the folders visited before and after this one (the last 8 each) |
| Up | the parent folder, with the folder you left selected |
| Refresh | reads the folder again |
| Home | your home folder (`/home/users/UID`), or `/home` if you have none |

Next to them is the path of the current folder; a long path shows its end.
Buttons that do not apply (Back with no history, Up at `/`) are dimmed.

The list fills the window at any size, maximised too, with a scrollbar when it
does not fit: the mouse wheel moves it 3 rows a notch, and a click on the
scrollbar a page. A folder shows up to 128 items. Every folder but `/` starts
with a `..` row: double-click it, or select it and press `Enter`, to go up.

Keys: `Up`/`Down`, `Page Up`/`Page Down`, `Home`/`End` move the selection,
`Enter` opens it, `Backspace` goes up and `F5` refreshes.

A single click selects an item; double-click a folder to enter it. Double-click
a `.c`, `.h`, `.txt` or `.kcc` file (case-insensitive) to open it in the IDE.
For a project manifest, the IDE opens the project rather than treating it as
ordinary text.

Double-click a program to run it in a new terminal:

- a `.uelf` built with kcc runs isolated, as with `run-kcc-user`;
- a program of `/bin` runs as if its name were typed: `GFXDEMO.ELF` runs
  `gfxdemo`. The disk keeps `/bin` in 8.3 names, so a name cut to 8 characters
  is matched with the program it starts (`HARDWARE.ELF` runs
  `hardware_info_app`, `PROCESS_.ELF` `process_monitor_app`). `IDE.ELF` opens
  the IDE. The ELF file itself is never loaded: only programs bundled with KOs
  run, in Ring 3. The others (`SHUTDOWN.ELF`, `CD.ELF`, `INIT.ELF`...) show
  *Not a program KOs can run*.

The File Browser does not run other file types on double-click.

Right-click a row or empty space in the list for Open / Run / Edit in IDE, Copy file,
Paste, Rename, Delete, New folder and Refresh. Actions that do not apply are
dimmed. Copy/Paste (`Ctrl+C` / `Ctrl+V`) handles one regular file of up to 1 MiB
on FAT32, including empty files and long names. Paste into another folder; it
never replaces an existing name or 8.3 alias. A folder is not copied recursively.

Delete opens a confirmation showing the file or folder name. Choose **Delete**
(or press `Y`) to remove it permanently; `Esc`, `N` or **Cancel** leave it
alone. `Enter` does not confirm deletion. Protected system paths and nonempty
folders cannot be removed through this dialog.
