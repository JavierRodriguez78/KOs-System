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
- The keypad: see below.

## The numeric keypad

| Keypad key | Num Lock on | Num Lock off |
|---|---|---|
| `7` `8` `9` | 7 8 9 | Home, Up, Page Up |
| `4` `5` `6` | 4 5 6 | Left, nothing, Right |
| `1` `2` `3` | 1 2 3 | End, Down, Page Down |
| `0` `.` | 0 `.` | Insert, Delete |
| `/` `*` `-` `+` Enter | the same | the same |

- **Num Lock starts on**, and its LED with it. The firmware's choice is
  not kept: SeaBIOS (QEMU) leaves it off. The Num Lock key toggles it, and
  the LED follows.
- **Shift** held swaps the two columns, as on a PC: Shift+keypad 4 is Left
  with Num Lock on and 4 with it off.
- The keypad gives the same characters on both layouts: `.` also on ES.
- **Program windows** (`<kos/gfx.h>`) get the digit as the key (`'7'`, text
  `'7'`) while Num Lock is on, and the navigation key (`KOS_GFX_KEY_HOME`,
  no text) while it is off. A key's release carries the key its press had,
  even if Num Lock or Shift changed in between.
- The Pause key's sequence (`E1 1D 45 ...`) does not toggle Num Lock, and
  the Shift the keyboard adds around the grey arrow keys while Num Lock is
  on (`E0 2A`, `E0 AA`) is not taken as Shift.
- USB keyboards work the same where the firmware presents them as PS/2
  (legacy USB support): KOs has no USB keyboard driver of its own yet.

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

[`tools/keyboard_numpad_test.py`](../../tools/keyboard_numpad_test.py)
(`--target keyboard-numpad-test`) types the keypad's keys at the text
shell's prompt: digits with Num Lock on, the history with its 8 (Up) when
off, digits with Shift, and digits again after Num Lock.

The code: `kernel/src/drivers/keyboard/keyboard_layout.cpp` (the tables,
the keypad and Num Lock, loading and saving), used by the PS/2 driver (`keyboard_drive.cpp`) and by
`ui/app_gfx.cpp`.
