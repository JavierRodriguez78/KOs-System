# x86-64 compatibility headers (#389)

Common kernel code built for x86-64 (today `kernel/src/fs/fat32.cpp`) includes
i386 kernel services by path: the VGA TTY, the logger, the i386 heap, the
thread manager. These headers stand in for them **only in the x86-64 build**
(the directory comes first on that build's include path for those files), with
the same names and the part of the API that common code uses:

| Header | i386 service | x86-64 stand-in (kernel/arch/x86_64/compat64.cpp) |
|---|---|---|
| `console/tty.hpp` | VGA text console | COM1, only while `kos64_fs_verbose` is set |
| `console/logger.hpp` | journal/serial logger | COM1 lines |
| `memory/heap.hpp` | i386 kernel heap | the x86-64 heap (`memory/heap64.hpp`) |
| `process/thread_manager.hpp` | per-thread disk counters | no counters (none yet on x86-64) |
| `lib/stdio.hpp` | `kos::sys::printf` | COM1 |

Nothing in here is compiled into the i386 kernel, and no i386 file changes.
