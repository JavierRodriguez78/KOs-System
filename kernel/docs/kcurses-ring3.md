# kcurses and top in protected mode

- Run `kcurses` in the text shell or graphical terminal for the protected
  demo. `kcurses_demo` and the historical spelling `kcursers_demo` are
  aliases for the same installed Ring 3 executable, /bin/kcurses.uelf. Press Q, Enter, or F10 to
  leave the demo; the foreground console and its history are restored.
- Run `top` for the htop-style view: per-core CPU bars, a separate memory
  bar, a highlighted process row and action keys. F1 opens help, F4 filters,
  F6 changes sort and F10 or Q quits. Use `top -n 2` for plain text.
  The monitor remains read-only and shows only processes belonging to the
  current UID. It cannot change priority or send signals.
- The demo, top and help own and draw their cells in user space through
  `<kos/kcurses.h>`. Presentation and keystrokes go through the existing
  bounded foreground console ABI. The launcher grants this surface only
  to the trusted applets, not to arbitrary ELFs or background output.
  The demo is loaded from disk and byte-verified against its immutable
  reference before any terminal grant. Both aliases resolve the canonical
  executable; they are not extra files.
- The previous `kcursers_demo.elf` is no longer installed in fresh images.
  A stale Ring 0 ELF from an older disk is still rejected in protected
  mode. The KCC source example in `/home/examples` remains a portable
  text-only demonstration. The new panel API is not a drop-in port of the
  old privileged C++ library.

```sh
cmake --build build --target ring3-kcurses-top-test
```

The test covers text and graphical terminals with 1 and 4 vCPU, protected
launch, rendering, sort and filter, batch output, and independent keys
and history in two graphical tabs. Both aliases and the exact installed
path are exercised; missing, different and unmarked private copies do not
receive the surface. The shared SDK remains unchanged.
