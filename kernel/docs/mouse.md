# Mouse

The mouse driver ([mouse_driver.cpp](../src/drivers/mouse/mouse_driver.cpp))
reads the pointer in one of two ways:

- **vmmouse** (QEMU, VMware, VirtualBox): absolute positions through the
  VMware backdoor, so the guest pointer follows the host's exactly. The PS/2
  interrupt only says that data is ready.
- **PS/2**: relative 3-byte packets, or 4-byte packets when the mouse has a
  wheel.

The serial log says which one is in use (`MOUSE: vmmouse absolute` or
`MOUSE: ps2 relative`) and whether the PS/2 mouse has a wheel
(`MOUSE wheel: yes`).

## The wheel

At start-up the driver asks the PS/2 mouse for the IntelliMouse protocol:
sample rates 200, 100 and 80, then the mouse's ID. A mouse with a wheel
answers 3 and sends a fourth byte with the wheel's movement; other mice stay
on 3-byte packets. vmmouse reports the wheel too.

Each notch becomes a `MouseScroll` input event (`scroll_data`: the pointer's
`x`, `y`, and `dy` > 0 when the wheel turns away from the user). The window
manager gives it to the window under the pointer, focused or not, never to a
window behind the taskbar or the title bar:

| Window | A notch |
|---|---|
| Terminal | 3 lines of the scrollback; new output does not move the view until you are back at the bottom |
| IDE | 3 lines of the part under the pointer: the editor, the project tree or the build output. The cursor stays where it is; a key or a click brings it back into view |
| Process Monitor | 3 rows of the process list |
| File Browser | a page of the list |
| Programs of the graphics API | a `MOUSE_WHEEL` event, for windows opened with ABI 3 or later ([gfx_api.md](gfx_api.md)). KOs Browser scrolls 3 lines |

Horizontal wheels (`dx`) are not read.

## Tests

In QEMU, by hand: the scrollback of a terminal after `ls bin`, an IDE with
`/home/examples/cubo.c`, a terminal behind the focused IDE, and KOs
Browser's start page. Once with vmmouse (the default) and once with only the
PS/2 mouse (`-machine vmport=off`), moving it with relative QMP events.
