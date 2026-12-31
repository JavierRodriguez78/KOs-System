# x86-64 processes, context switch and the syscall ABI (#385)

Tracker #378. After the address space (#383) and interrupts (#384), the
x86-64 kernel runs processes in Ring 3: each one has its own address space,
its own kernel stack and its own FPU/SSE state. Processes reach the kernel
only through a versioned syscall ABI.

| Part | Where |
|---|---|
| The ABI (registers, operations, records) | `kernel/include/kos/user_syscall64.h` |
| The built-in programs, the program window | `kernel/include/kos/user_image64.h` |
| ELF64 files and the SDK (#386) | [x86_64-elf.md](x86_64-elf.md) |
| Decisions: process table, Ring 3 frame rule, `Dispatch()` | `kernel/include/process/x64_process.hpp` |
| Bounded copies of user memory | `kernel/include/memory/uaccess64.hpp` |
| Machine side: spaces, switching, hooks | `kernel/arch/x86_64/process64.cpp` |
| Ring 3 self-test programs | `kernel/arch/x86_64/user/selftest64.c` (an ELF64, #386) |
| Host tests | `kernel/tests/process/test_x64_process.cpp` (`process64_tests`, CI) |

## The ABI (version 1)

It uses the same operation numbers, version and error codes as the i386 ABI
(`kos/user_syscall.h`). The host test checks with `static_assert` that the
two headers agree. x86-64 has only these operations for now; any other
number answers `E_OPERATION`.

| Register | In | Out |
|---|---|---|
| `int $0x83` | the only gate with DPL 3; every other vector from Ring 3 is a #GP | |
| RAX | `(version << 16) \| op`; bits 63:32 must be 0 | result (negative: `KOS64_SC_E_*`) |
| RDI, RSI, RDX | arguments 0, 1, 2; unused ones must be 0 | unchanged |
| everything else | | unchanged: RCX, R11, RFLAGS (DF included), SSE/x87 |

| Op | Arguments | Result |
|---|---|---|
| `DISCOVER` (version 0) | all 0 | 1 |
| `GET_ABI_INFO` 1 | RDI buffer, RSI = 16 | size, version, 4096, 64 |
| `YIELD` 2 | — | 0; other ready processes run first |
| `CONSOLE_WRITE` 3 | RDI = 1, RSI text, RDX ≤ 128 | bytes written |
| `EXIT` 4 | RDI 0–255 | does not return |
| `SLEEP_TICKS` 32 | RDI 1–100 | 0, after that many 10 ms ticks |
| `UPTIME` 36 | all 0, or RDI u64 buffer, RSI = 8 | ms; or 0 with µs written |
| `SPAWN` 114 | RDI program (below 0x100: a self-test program; 0x100 + n: built-in ELF image n), RSI argument | the child's pid |
| `WAIT` 115 | RDI pid (0: any child), RSI record, RDX = 24 | the child's pid; record: pid, how (exited / faulted), code (exit code / vector), CPU error code, CR2 |
| `CPU_INFO` 116 (#387) | all 0 | `(CPUs online << 16) \| the CPU running the caller`; the number is reserved in the i386 header too |

Bad arguments get an error, never a fault in the kernel:

| Error | When |
|---|---|
| `E_ARGUMENT` | wrong size, a non-zero unused argument, high selector bits, a value out of range, an unknown program |
| `E_ADDRESS` | memory that is not the caller's own: a kernel or non-canonical address, page 0, an unmapped page, a read-only page for an output, a range across the stack guard |
| `E_HANDLE` | console handle other than 1; WAIT with no such child |
| `E_VERSION` / `E_OPERATION` | unknown version / unknown operation |
| `E_CAPACITY` / `E_MEMORY` | the table is full / out of frames |
| `E_FORMAT` | SPAWN: the ELF file was refused (#386); nothing was mapped |

### User memory

`uaccess64` never dereferences a user address in Ring 0:

1. It walks the process's own page tables (`vm64::Space::Query`). Every page
   of the range must be present, user and the process's own, and writable
   for an output.
2. Only then does it copy, through the kernel's view of the frame.
3. A copy moves at most 4096 bytes. On error nothing has moved.

This way SMAP stays on, the copy does not depend on the loaded CR3, and
WAIT can write into a parent that is not running. The interrupt stub sets
RFLAGS to 2 on entry. Ring 3 may set AC, and with AC set SMAP would be off
inside the kernel.

## Processes

- **Image.** Every process is made from a static ELF64 file built into the
  kernel (`.incbin`), checked each time before anything is mapped
  ([x86_64-elf.md](x86_64-elf.md), #386). The self-test image holds init
  and its programs; the SDK's `hello64` and `crash64` are files of their own.
- **Address space.** Each process gets private copies of every page:
  - each ELF segment with its own permissions: code RX, read-only data R
    and NX, data and bss RW and NX (never W+X);
  - a 64 KiB stack under `0x7fffffff0000`, with an unmapped page below it;
  - the kernel half shared, supervisor-only.
- **Kernel stack.** 16 KiB above a guard page, one per slot, allocated once.
- **FPU.** CR0.EM off, CR0.MP on, CR4.OSFXSR and OSXMMEXCPT on. Each process
  has a 512-byte FXSAVE area, saved and restored when the CPU changes
  process. A new process starts from the reset state: MXCSR 0x1F80, FCW
  0x37F, every x87 and XMM register zero, never another process's values.
  The kernel is built without SSE/x87, so the state changes only in Ring 3.
- **Table.** 16 slots. Pids start at 1 and increase.
  - EXIT, or a fault, frees the address space at once. The slot stays a
    zombie until the parent waits.
  - WAIT reaps a zombie child at once, or blocks until a child ends.
  - A child whose parent has ended is reaped by the kernel when it ends.

## Context switch

Every entry from Ring 3 leaves its frame at the top of the process's kernel
stack (RSP0). `kos64_interrupt` returns the frame to resume, and `traps.S`
loads RSP from it, pops the registers and does `iretq`. A switch is
returning another process's frame, with CR3, TSS.RSP0 and the FPU state
changed to match. When no process is ready, the CPU's idle loop runs (`kos64_processes_run`
on the BSP, `kos64_ap_main` on an AP, `sti; hlt`): it is just one more saved
context, one per CPU.

With several CPUs (#387, [x86_64-smp.md](x86_64-smp.md)) every CPU runs
processes from the same table: the running slot, the idle frame and the
counters are per CPU, the TSS (so RSP0) is per CPU, and one lock keeps one
CPU at a time in the kernel. A process may resume on any CPU; its FPU state
is saved before the lock is released.

| Trigger | Effect |
|---|---|
| PIT tick (10 ms, the BSP) | sleepers wake; the running process is preempted if another one is ready |
| local APIC timer tick (10 ms, each AP) | the same on that AP (#387) |
| `YIELD` | the next ready process runs |
| `SLEEP`, a blocking `WAIT` | the process waits; the next ready process (or idle) runs |
| `EXIT`, a fault | the process ends; the next ready process (or idle) runs |

Before any process resumes, its frame must pass `SafeUserFrame`: CS 0x23,
SS 0x1B, IF on, IOPL 0, no NT/VM, RIP and RSP in the user half. A corrupted
saved frame or kernel stack stops the kernel. A live Ring 3 frame with
invalid flags (e.g. NT), RIP or RSP instead ends only that process (#GP or
#SS in WAIT, no selector/CR2). The check runs before a syscall is dispatched
or a timer can schedule the frame, and before other interrupts return. No Ring 0 fallback; `kos64.selftest=ring0-frame` checks it.
Address-space creation also checks the shared kernel-half result before
mapping the image, rolling back a failed allocation.

## The self-test

init (pid 1) runs 53 checks in Ring 3 and prints one `init: …: PASS` line
for each:

- the ABI, with every kind of bad argument;
- registers, DF and IF kept across a system call;
- private data and bss;
- eleven faults: kernel memory, `cli`, `int $0x80`, an I/O port, writing its
  own code, `ud2`, below the stack, invalid user stacks on direct syscall,
  yield and interrupt return, and invalid return flags. Each ends only the
  child; WAIT reports the vector, error and CR2 (zero for synthetic faults);
- SSE/x87 state across yields and preemption, two processes at once;
- results that do not depend on the switches;
- WAIT for any child;
- the full table;
- ELF64 programs (#386): `hello64` exits with 42, `crash64` ends by #PF
  while a computation beside it gets its own result, an ELF32 and unknown
  images are refused;
- several CPUs (#387): CPU_INFO, and eight workers at once that see Ring 3
  run on every CPU online while each keeps its own page;
- an orphan.

Then the kernel checks that init exited with 0, that every process was
reaped and that every frame came back.

`boot-test` checks more on top of that:

- init's output is the same on every boot: the switches change nothing
  that is computed;
- with SMEP+SMAP, without NX and with 5 GiB of memory;
- with 1, 2 and 4 vCPUs, init's output the same (#387);
- the ring0-frame self-test stops the kernel.

`uefi-boot-test` runs the same programs under OVMF.

Checked by mutation: without FXSAVE/FXRSTOR the two FPU checks fail.

## Limits

- One lock for the whole kernel (#387): Ring 3 runs in parallel, the
  kernel does not. No IPI wakes an idle AP: it looks at its next tick.
- No file system: the ELF files are built into the kernel (#386 loads
  them; files from a disk come with #389).
- No user memory allocation, signals or kill.
- `int $0x83` only: SYSCALL/SYSRET can come later behind the same register
  contract.

## Review revalidation (31 December 2026)

Integrated main 9b83b12c (merged #634). Host process, interrupt, VM and
BootInfo suites passed with ASan/UBSan; ELF64 check, BIOS and OVMF boot
matrices passed with 42 init checks and 11 child faults, preserving the
Ring 0 frame and fatal armed-probe regressions. The normal i386 ISO/FAT32
and ELF32 check passed, along with cpuload (9/9) and presentation
(8/8) scenarios at 1/4 vCPU. The earlier hosted cpuload timeout did not
recur locally; no i386 behavior or CI requirements were weakened.
