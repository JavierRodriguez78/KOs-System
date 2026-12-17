# Programs and their memory

Every program (an ELF from `/bin` or built by kcc) runs in its own address
space, so programs in different terminals run at the same time: `top` in one
terminal, a kcc build in another and a build in the desktop IDE do not wait
for each other.

For the planned user/kernel boundary, see the [Ring 3 isolation contract](ring3.md).

## Address spaces

`kos::memory::AddressSpace` (in `memory/paging.hpp`) is a page directory per
program. It shares the kernel's page tables, except for:

- the program region, 0x01000000-0x02000000 (16 MiB), with page tables of its
  own that start empty. Every program is linked at 0x01000000, and each one
  gets its own frames there;
- the first page table, which it copies, so that the API page at 0x0007F000
  is private: it holds the program's arguments (`argc`/`argv`), command line
  and working directory after the function table.

A new program starts with a copy of its caller's API page. When it ends, its
working directory goes back to the caller (that is how `cd`, a program, changes
the shell's directory). `ApiTable::run` keeps the caller's arguments and
directory as they were.

The kernel's own changes reach every program at once: a new kernel page table
(the heap grows) is copied into every directory, and changes to the first table
are copied into each private copy. Page directories and tables come from the
frames below 16 MiB (`PMM::AllocLowFrame`), which every address space maps
one-to-one; other memory is handed out from above 16 MiB first.

A thread records its address space in `Thread::page_dir` (0 = the kernel's).
A thread switch to another program loads its directory in the interrupt stub,
after it leaves the old thread's stack and before it uses the new one: either
one may be private memory of its program (kcc runs on a 512 KiB stack in its
own data). For the same reason the scheduler builds the resumed thread's
interrupt frame in a per-CPU buffer (`PerCpu::staged_frame`), and the stub
copies it onto the new stack.

## Lifetime

`ELFLoader::LoadAndExecute` creates the space, switches the calling thread into
it, loads and runs the program, and switches back. References keep a space
alive:

- each thread in it (app worker threads, `thread_create`, inherit their
  creator's space);
- the program while it runs. That reference also holds the caller's space.

When the program returns, its workers are ended and its memory is freed as soon
as the last of them is gone. If the thread running a program is ended (process
monitor, `top`), reaping it drops all of these references, so its memory and
its caller's go back too.

A thread that sets arguments or a directory (shells, the IDE's build thread)
gets a space of its own with only the API page, so shells in several terminals
keep their own state.

## Shared state

- Keys: every terminal has its own queue. Keys typed in a terminal's window go
  to the program running there; `key_poll` reads the queue of the calling
  thread's terminal (workers are bound to their creator's terminal). Programs
  without a terminal share one queue.
- Files: the mounted filesystem sits behind a lock (`fs::LockedFilesystem`),
  recursive and dropped if its holder is ended.
- Frames: the physical allocator and the paging code take spinlocks with
  interrupts off.
- Output capture (`TTY::BeginCapture`) is per thread.

## Floating point

Every thread has its own x87 FPU state (#84): the eight registers, the
control word (rounding and precision) and the status word.

- **On a switch** the scheduler saves the state of the thread leaving the
  CPU with `FNSAVE` and loads the state of the next one with `FRSTOR`
  (`Thread::fpu_state`, 108 bytes). Both work on every x86 CPU and need no
  alignment or CR4 setup. A thread that never ran starts with `FNINIT`.
- **The kernel never uses the FPU**: it is built without float code, so the
  state on the CPU while an interrupt is handled is still the interrupted
  thread's. Kernel code must stay that way.
- **Programs** start with a clean FPU (`FNINIT` before `main`) and leave a
  clean one, even when they run in a thread that ran another program.
- **Cost:** a save and a load on every switch, also for threads that do not
  use the FPU (a few hundred cycles; switches happen every few ms).
- **Not saved:** SSE/MMX registers. Programs are built with `-mno-sse
  -mno-mmx`, and CR4 does not enable SSE.

`fputest [THREADS] [SECONDS]` checks it: each thread sets its own rounding
mode, fills the eight registers and spins long enough to be switched out,
then checks that the registers, the control word and a rounding in its own
mode are still its own. Half of the workers share CPU 0 with the main thread.
Before #84, 667 of 4621 rounds lost their state on one CPU in QEMU; now
every round passes on 1 and 4 CPUs.

## Files

| File | Role |
|------|------|
| `src/memory/paging.cpp`, `include/memory/paging.hpp` | `AddressSpace`: page directories per program, kernel changes copied into each |
| `src/memory/pmm.cpp` | Frame allocator lock, `AllocLowFrame` for page tables |
| `src/lib/elfloader.cpp` | Loads a program into a new space, kernel stack for nested runs |
| `src/process/scheduler.cpp` | `Thread::page_dir` and the FPU state on every switch, freeing spaces when threads are reaped |
| `arch/x86/hardware/interrupts/interruptstubs.s` | CR3 load and frame copy between the two stacks |
| `src/lib/sysapi.cpp` | Arguments and directory in the API page, key queue per terminal, `RunCommand` |
| `src/lib/syscall_table_init.cpp` | Worker threads per program |
| `src/fs/filesystem.cpp` | `LockedFilesystem` |

## Known limits

- Each program has 16 MiB (0x01000000-0x02000000) and its file must be under
  256 KB.
- Programs run in ring 0: they cannot overwrite each other by accident, but
  this is not protection against a malicious program.
- A shell ended from the process monitor leaves its terminal window open but
  frozen.
