#ifndef KOS_USER_SYSCALL64_H
#define KOS_USER_SYSCALL64_H

/* KOs x86-64 Ring 3 syscall ABI, version 1 (#385, tracker #378).
 *
 * The same operation numbers, version and error codes as the i386 ABI
 * (kos/user_syscall.h); a host test checks that they stay equal. Only the
 * operations listed here exist on x86-64 so far; any other is
 * KOS_SC_E_OPERATION.
 *
 * Register contract:
 *   int $0x83 (an interrupt gate Ring 3 may use; every other vector is #GP)
 *   RAX  in: selector = (version << 16) | op; bits 63:32 must be 0
 *        out: the result, a signed 64-bit value (negative = KOS_SC_E_*)
 *   RDI, RSI, RDX: arguments 0, 1, 2 (unused ones must be 0)
 *   Every other register, RFLAGS and the SSE/x87 state come back as they
 *   were (RCX and R11 included). RFLAGS: IOPL stays 0, IF stays on.
 *
 * Addresses are user addresses of the calling process: a range must lie in
 * its own pages (user half, mapped, writable for outputs). The kernel never
 * dereferences them in Ring 0: it reads the process's page tables and
 * copies through its own map, at most KOS64_SC_MAX_COPY bytes per call.
 */
#define KOS64_SC_VECTOR         0x83
#define KOS64_SC_ABI_VERSION    1
#define KOS64_SC_MAX_COPY       4096

#define KOS64_SC_DISCOVER       0   /* version 0 forever: returns the ABI version */
#define KOS64_SC_GET_ABI_INFO   1   /* RDI buffer, RSI = 16 */
#define KOS64_SC_YIELD          2
#define KOS64_SC_CONSOLE_WRITE  3   /* RDI = STDOUT (1), RSI text, RDX bytes <= 128 */
#define KOS64_SC_EXIT           4   /* RDI code 0-255; never returns */
#define KOS64_SC_SLEEP_TICKS   32   /* RDI ticks 1-100 (10 ms each) */
#define KOS64_SC_UPTIME        36   /* all 0: ms in RAX; or RDI u64 buffer, RSI = 8: microseconds */
#define KOS64_SC_SPAWN        114   /* RDI program (kos/user_image64.h), RSI argument: the child's pid */
#define KOS64_SC_WAIT         115   /* RDI pid (0 = any child), RSI record, RDX = 24: the pid */
#define KOS64_SC_CPU_INFO     116   /* all 0: (CPUs online << 16) | the CPU running the caller (#387) */

/* #389: the session's programs (kernel/docs/x86_64-apps.md). The records and
 * limits are those of kos/user_syscall.h, the same bytes on both ABIs
 * (kos_user_dirent_t, kos_user_process_info_t, kos_user_exec_request_t),
 * except the gfx records with a pointer (kos/gfx.h: the surface is 32 bytes). */
#define KOS64_SC_PROCESS_INFO   5   /* RDI record, RSI = 148: pid, parent, uid, gid, cwd */
#define KOS64_SC_CONSOLE_READ   6   /* RDI = STDIN (2): a character of the typed line, E_AGAIN when none */
#define KOS64_SC_FILE_OPEN      7   /* RDI path, RSI KOS_SC_OPEN_*: a handle */
#define KOS64_SC_FILE_READ      8   /* RDI handle, RSI buffer, RDX bytes <= 256 */
#define KOS64_SC_FILE_WRITE     9   /* RDI handle, RSI buffer, RDX bytes <= 256: appended */
#define KOS64_SC_FILE_CLOSE    10
#define KOS64_SC_FILE_LIST     11   /* RDI directory handle, RSI dirent, RDX = 776: 1, or 0 at the end */
#define KOS64_SC_GFX_OPEN      13   /* RDI kos_gfx_window_desc_t, RSI = 72: the window */
#define KOS64_SC_GFX_PRESENT   14   /* RDI window, RSI kos_gfx_surface_t, RDX = 32 */
#define KOS64_SC_GFX_EVENT     15   /* RDI window, RSI kos_gfx_event_t, RDX = 32: 1, or 0 when none */
#define KOS64_SC_GFX_CLOSE     16
#define KOS64_SC_FILE_MKDIR    24   /* RDI path, RSI 0 or KOS_SC_MKDIR_PARENTS */
#define KOS64_SC_FILE_RENAME   25   /* RDI from, RSI to (never replaces) */
#define KOS64_SC_FILE_REMOVE   26   /* RDI path (not a directory) */
#define KOS64_SC_CHDIR        117   /* RDI path */
#define KOS64_SC_EXEC         118   /* RDI kos_user_exec_request_t, RSI = 264: the child's pid */
#define KOS64_SC_STDIN          2
#define KOS64_SC_GFX_SURFACE_SIZE 32
#define KOS64_SC_GFX_EVENT_SIZE   32
#define KOS64_SC_GFX_DESC_SIZE    72

#define KOS64_SC_STDOUT         1
#define KOS64_SC_MAX_WRITE    128
#define KOS64_SC_SLEEP_MAX    100
#define KOS64_SC_ABI_INFO_SIZE 16
#define KOS64_SC_WAIT_SIZE     24

/* How a child ended (kos64_wait_t.how) */
#define KOS64_END_EXITED        1   /* code = its exit code */
#define KOS64_END_FAULTED       2   /* code = the exception vector, address = CR2 for #PF */

#define KOS64_SC_OK             0
#define KOS64_SC_E_NOT_FOUND   (-2)
#define KOS64_SC_E_IO          (-5)
#define KOS64_SC_E_AGAIN       (-11)   /* CONSOLE_READ: nothing typed yet; try again */
#define KOS64_SC_E_ACCESS      (-13)
#define KOS64_SC_E_EXISTS      (-17)
#define KOS64_SC_E_UNAVAILABLE (-19)   /* no volume, no desktop */
#define KOS64_SC_E_IS_DIR      (-21)
#define KOS64_SC_E_TOO_LONG    (-36)
#define KOS64_SC_E_FORMAT      (-8)    /* SPAWN: the ELF image was refused (ENOEXEC) */
#define KOS64_SC_E_HANDLE      (-9)    /* WAIT: no such child */
#define KOS64_SC_E_MEMORY      (-12)
#define KOS64_SC_E_ADDRESS     (-14)
#define KOS64_SC_E_ARGUMENT    (-22)
#define KOS64_SC_E_CAPACITY    (-28)
#define KOS64_SC_E_OPERATION   (-38)
#define KOS64_SC_E_VERSION     (-93)

#define KOS64_SC_ENCODE(v, op)  ((((v) & 0xFFFFu) << 16) | ((op) & 0xFFFFu))

#ifndef __ASSEMBLER__
typedef struct kos64_abi_info {
    __UINT32_TYPE__ size;       /* 16 */
    __UINT32_TYPE__ version;    /* KOS64_SC_ABI_VERSION */
    __UINT32_TYPE__ max_copy;   /* KOS64_SC_MAX_COPY */
    __UINT32_TYPE__ pointer_bits;   /* 64 (0 in the i386 record) */
} kos64_abi_info_t;

typedef struct kos64_wait {
    __UINT32_TYPE__ pid;
    __UINT32_TYPE__ how;        /* KOS64_END_* */
    __UINT32_TYPE__ code;
    __UINT32_TYPE__ error;      /* FAULTED: the CPU's error code (0 when none) */
    __UINT64_TYPE__ address;
} kos64_wait_t;

#ifdef __cplusplus
static_assert(sizeof(kos64_abi_info_t) == KOS64_SC_ABI_INFO_SIZE, "x86-64 ABI info layout");
static_assert(sizeof(kos64_wait_t) == KOS64_SC_WAIT_SIZE, "x86-64 wait record layout");
#else
_Static_assert(sizeof(kos64_abi_info_t) == KOS64_SC_ABI_INFO_SIZE, "x86-64 ABI info layout");
_Static_assert(sizeof(kos64_wait_t) == KOS64_SC_WAIT_SIZE, "x86-64 wait record layout");
#endif

#if defined(__x86_64__) && !defined(KOS64_KERNEL)
#define KOS64_SC_STR_I(v) #v
#define KOS64_SC_STR(v) KOS64_SC_STR_I(v)
static inline __INT64_TYPE__ kos64_syscall3(__UINT64_TYPE__ selector, __UINT64_TYPE__ a0,
                                            __UINT64_TYPE__ a1, __UINT64_TYPE__ a2) {
    __asm__ volatile("int $" KOS64_SC_STR(KOS64_SC_VECTOR)
                     : "+a"(selector) : "D"(a0), "S"(a1), "d"(a2) : "memory", "cc");
    return (__INT64_TYPE__)selector;
}
#undef KOS64_SC_STR
#undef KOS64_SC_STR_I
#endif
#endif
#endif
