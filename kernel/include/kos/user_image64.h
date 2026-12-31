#ifndef KOS_USER_IMAGE64_H
#define KOS_USER_IMAGE64_H

/* The built-in x86-64 Ring 3 image (#385): a flat binary loaded at
 * KOS64_IMAGE_BASE, header first. The kernel checks every field before it
 * maps anything; a process gets private copies of all its pages. Loading
 * ELF files from a disk comes with #386. */
#define KOS64_IMAGE_BASE     0x400000ull
#define KOS64_IMAGE_MAGIC    0x5536344Bu     /* "K64U" */
#define KOS64_IMAGE_VERSION  1u
#define KOS64_IMAGE_MAX      (1024u * 1024u) /* text + data + bss */

/* The stack: 16 pages under KOS64_STACK_TOP, an unmapped page below them */
#define KOS64_STACK_TOP      0x00007FFFFFFF0000ull
#define KOS64_STACK_PAGES    16u

/* Programs of the self-test image (RDI at entry; RSI = the spawn argument) */
#define KOS64_PROG_INIT      0   /* the test driver, pid 1 */
#define KOS64_PROG_FPU       1   /* SSE/x87 state across yields and preemption */
#define KOS64_PROG_PRIVATE   2   /* sees its own copy of the data, not its parent's */
#define KOS64_PROG_FAULT     3   /* does a forbidden thing (RSI picks which) */
#define KOS64_PROG_SLEEP     4   /* sleeps RSI ticks, exits with RSI */
#define KOS64_PROG_COUNT     5   /* a computation full of yields: same result every time */
#define KOS64_PROG_ORPHAN    6   /* spawns a sleeper and exits without waiting */
#define KOS64_BUILTIN_PROGRAMS 7
/* Registered static ELF64 fixtures, loaded in their own address spaces. */
#define KOS64_PROG_ELF_HELLO  7
#define KOS64_PROG_ELF_FAULT  8
#define KOS64_PROGRAMS       9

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

#ifndef __ASSEMBLER__
typedef struct kos64_image_header {
    __UINT32_TYPE__ magic;
    __UINT32_TYPE__ version;
    __UINT64_TYPE__ entry;       /* in the text */
    __UINT64_TYPE__ text_end;    /* page aligned: text and rodata below, RX */
    __UINT64_TYPE__ data_end;    /* the file ends here */
    __UINT64_TYPE__ bss_end;     /* zeroed up to here, RW */
    __UINT32_TYPE__ programs;    /* valid values of RDI */
    __UINT32_TYPE__ reserved;
} kos64_image_header_t;
#endif
#endif
