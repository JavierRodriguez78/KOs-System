# The keyboard's layout

A PS/2 key tells KOs where it is, not what is printed on it. The layout says
which character each key gives. KOs has two:

| Layout | Name in KOs | Keyboard |
|---|---|---|
| `ES` | Spanish (Spain) | the default |
| `US` | English (US) | |

The same layout serves the shells (desktop and text mode), the desktop's
windows and the programs' windows: `text` in [`<kos/gfx.h>`](gfx_api.md)
key events follows it. A program's `key` code still names the key by its
position on a US keyboard (`'a'`, `';'`), whatever the layout.

## Changing it

- **The taskbar**: the button at its right end shows a small keyboard and the
  layout in use (`ES`). A click opens a menu with both; choose one and it
  takes effect at once.
- **The disk**: the choice is saved in `/ETC/KEYBOARD.CFG`, one line
  `layout=es` or `layout=us`. KOs reads it when it mounts the disk, before
  the login screen, also in text mode. Without the file (or with an unknown
  name) the layout is ES.

Restart and shut down, which the taskbar's **R** button used to offer, are
in the [applications menu](desktop_apps.md#log-out-restart-and-shut-down).

## Spanish (ES)

Shift and AltGr (the right Alt) work as on a Spanish keyboard:

| Key (where US has) | Alone | Shift | AltGr |
|---|---|---|---|
| `º` (`` ` ``) | | | `\` |
| `1` `2` `3` `4` | 1 2 3 4 | `!` `"` · `$` | `\|` `@` `#` `~` |
| `5` `6` `7` `8` `9` `0` | 5 6 7 8 9 0 | `%` `&` `/` `(` `)` `=` | |
| `'` (`-`) | `'` | `?` | |
| `` ` `` (`[`) | `` ` `` | `^` | `[` |
| `+` (`]`) | `+` | `*` | `]` |
| `´` (`'`) | | | `{` |
| `ç` (`\`) | | | `}` |
| `,` `.` `-` (`,` `.` `/`) | `,` `.` `-` | `;` `:` `_` | |
| `<` (the key left of Z) | `<` | `>` | |

- **Only ASCII**: ñ, ç, the accents (´ ¨), º, ª, ·, ¡, ¿, ¬ and € give
  nothing yet. The terminals, the shells and the 8x8 font are ASCII, and
  some of those codes are taken by keys such as Page Up (0xF1, which is `ñ`
  in Latin-1).
- `` ` `` and `^` are dead keys on a real Spanish keyboard; here they type
  the character at once.
- The keypad gives the same characters on both layouts.

## For tests in QEMU

QEMU's `send-key` names keys by their place on a US keyboard, so with ES
`minus` types an apostrophe and `slash` types `-`.
[`tools/kos_keys.py`](../../tools/kos_keys.py) gives the keys for each
character on either layout (`kos_keys.events("-")`); the tools that type in
KOs use it.

[`tools/keyboard_layout_test.py`](../../tools/keyboard_layout_test.py)
(`cmake --build build --target keyboard-layout-test`) types every ASCII
symbol in text mode on a fresh disk (ES) and reads it back from the screen,
changes the layout to US with the taskbar's button, and boots again to check
that US was kept and types right.

The code: `kernel/src/drivers/keyboard/keyboard_layout.cpp` (the tables,
loading and saving), used by the PS/2 driver (`keyboard_drive.cpp`) and by
`ui/app_gfx.cpp`.
