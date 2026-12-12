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
