#ifndef KOS_USER_IMAGE64_H
#define KOS_USER_IMAGE64_H

/* The built-in x86-64 Ring 3 programs (#385, #386): static ELF64
 * executables included in the kernel (kernel/arch/x86_64/user/), checked by
 * kernel/include/process/elf64.hpp every time a process is made from one.
 * Segments may lie from KOS64_IMAGE_FIRST up to the stack's guard page,
 * KOS64_IMAGE_MAX bytes of pages in all. The SDK links at KOS64_IMAGE_BASE. */
#define KOS64_IMAGE_FIRST    0x10000ull
#define KOS64_IMAGE_BASE     0x400000ull
#define KOS64_IMAGE_MAX      (4u * 1024u * 1024u)

/* The stack: 16 pages under KOS64_STACK_TOP, an unmapped page below them */
#define KOS64_STACK_TOP      0x00007FFFFFFF0000ull
#define KOS64_STACK_PAGES    16u

/* SPAWN's program number (RDI): below KOS64_SPAWN_ELF, a program of the
 * self-test image (its entry gets RDI = program, RSI = the argument);
 * KOS64_SPAWN_ELF + n, built-in ELF image n (RDI = 0, RSI = the argument). */
#define KOS64_SPAWN_ELF      0x100u
#define KOS64_ELF_SELFTEST   0   /* selftest64.c: init and the programs below */
#define KOS64_ELF_HELLO      1   /* hello64.c (the SDK): writes a line, exits with 42 */
#define KOS64_ELF_CRASH      2   /* crash64.c (the SDK): writes a line, then reads page 0 */
#define KOS64_ELF_I386       3   /* an ELF32 i386 program: always refused (E_FORMAT) */
#define KOS64_ELF_LEGACY_HELLO 4 /* compatible #640 fixture */
#define KOS64_ELF_LEGACY_FAULT 5 /* compatible #640 fixture */
#define KOS64_ELF_IMAGES     6
#define KOS64_HELLO_CODE     42

/* Programs of the self-test image (RDI at entry; RSI = the spawn argument) */
#define KOS64_PROG_INIT      0   /* the test driver, pid 1 */
#define KOS64_PROG_FPU       1   /* SSE/x87 state across yields and preemption */
#define KOS64_PROG_PRIVATE   2   /* sees its own copy of the data, not its parent's */
#define KOS64_PROG_FAULT     3   /* does a forbidden thing (RSI picks which) */
#define KOS64_PROG_SLEEP     4   /* sleeps RSI ticks, exits with RSI */
#define KOS64_PROG_COUNT     5   /* a computation full of yields: same result every time */
#define KOS64_PROG_ORPHAN    6   /* spawns a sleeper and exits without waiting */
#define KOS64_BUILTIN_PROGRAMS 7
#define KOS64_PROG_ELF_HELLO  7
#define KOS64_PROG_ELF_FAULT  8
#define KOS64_PROG_SMP        9   /* self-test image (#387): keeps a page of its own while CPUs share the work */
#define KOS64_PROGRAMS       10

#define KOS64_FAULT_KERNEL_READ   0   /* #PF: a kernel address */
#define KOS64_FAULT_CLI           1   /* #GP: a privileged instruction */
#define KOS64_FAULT_INT80         2   /* #GP: a gate Ring 3 may not use */
#define KOS64_FAULT_PORT          3   /* #GP: I/O port, IOPL 0 and no bitmap */
#define KOS64_FAULT_WRITE_CODE    4   /* #PF: its own code is read-only */
#define KOS64_FAULT_UD2           5   /* #UD */
#define KOS64_FAULT_STACK_GUARD   6   /* #PF: below its stack */
#define KOS64_FAULT_RETURN_STACK  7   /* invalid user RSP on direct syscall return */
#define KOS64_FAULT_YIELD_STACK   8   /* invalid user RSP on a yielding syscall */
#define KOS64_FAULT_TICK_STACK    9   /* invalid user RSP on asynchronous interrupt */
#define KOS64_FAULT_RETURN_FLAGS 10   /* NT set by user before return */
#define KOS64_FAULTS              11

#endif
