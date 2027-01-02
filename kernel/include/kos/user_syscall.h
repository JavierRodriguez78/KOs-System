#ifndef KOS_USER_SYSCALL_H
#define KOS_USER_SYSCALL_H

/* KOs i386 Ring 3 syscall ABI. Kept separate from the legacy ApiTable. */
#define KOS_SC_VECTOR           0x83
#define KOS_SC_ABI_VERSION      1
#ifdef __ASSEMBLER__
#define KOS_SC_ENCODE(v, op)    (((v) << 16) | (op))
#endif

/* DISCOVER is version 0 forever. Other operations use ABI version 1. */
#define KOS_SC_DISCOVER         0
#define KOS_SC_GET_ABI_INFO     1
#define KOS_SC_YIELD            2
#define KOS_SC_CONSOLE_WRITE    3
#define KOS_SC_EXIT             4
#define KOS_SC_PROCESS_INFO     5
#define KOS_SC_CONSOLE_READ     6
#define KOS_SC_FILE_OPEN        7
#define KOS_SC_FILE_READ        8
#define KOS_SC_FILE_WRITE       9
#define KOS_SC_FILE_CLOSE      10
#define KOS_SC_FILE_LIST       11
#define KOS_SC_BUILD_PUBLISH   12
#define KOS_SC_GFX_OPEN        13
#define KOS_SC_GFX_PRESENT     14
#define KOS_SC_GFX_EVENT       15
#define KOS_SC_GFX_CLOSE       16
#define KOS_SC_AUDIO_OPEN      17
#define KOS_SC_AUDIO_WRITE     18
#define KOS_SC_AUDIO_STATUS    19
#define KOS_SC_AUDIO_CLOSE     20
#define KOS_SC_MEDIA_FEATURES  21
#define KOS_SC_NET_INFO        22
#define KOS_SC_PROC_CANCEL     23
#define KOS_SC_FILE_MKDIR      24
#define KOS_SC_FILE_RENAME     25
#define KOS_SC_FILE_REMOVE     26
#define KOS_SC_MKDIR_PARENTS    1
#define KOS_KCC_USER_ELF_FLAGS 0x4B4F5301
/* A Ring 3 program file (as kcc writes it and the kernel reads it) is at most
   KOS_KCC_USER_IMAGE_MAX bytes; loaded, with its bss, it spans at most
   KOS_USER_MEMORY_MAX bytes from 0x01000000: the 16 MiB user window less the
   64 KiB stack and the guard page below it. */
#define KOS_KCC_USER_IMAGE_MAX (2 * 1024 * 1024)
#define KOS_USER_MEMORY_MAX    (0x01000000 - 0x11000)
#define KOS_SC_STDIN            2
#define KOS_SC_OPEN_READ        0
#define KOS_SC_OPEN_APPEND      1
#define KOS_SC_OPEN_DIRECTORY   2
/* Web server role only (#617, kernel/docs/webserver-static.md): a read-only
   content root (absolute path: a folder inside the caller's home or /srv),
   then files relative to it: FILE_OPEN(rel, OPEN_WEB_FILE, root handle).
   Names must match exactly (no 8.3 alias, no other case), .html/.htm/.css
   only, nothing hidden; FILE_READ_AT fails (E_IO) once the file changed. */
#define KOS_SC_OPEN_WEB_ROOT    3
#define KOS_SC_OPEN_WEB_FILE    4
#define KOS_SC_IO_BYTES       256
#define KOS_SC_HANDLE_LIMIT     8
#define KOS_SC_PATH_CAPACITY  512
#define KOS_SC_DIRENT_SIZE    776
#define KOS_SC_DIRENT_DIR       1
#define KOS_SC_DIRENT_HIDDEN    2
#define KOS_SC_CWD_CAPACITY   128
#define KOS_SC_PROCESS_INFO_SIZE 148
#define KOS_SC_STDOUT           1
#define KOS_SC_MAX_WRITE        128
#define KOS_SC_ABI_INFO_SIZE    16

/* Read-only system snapshots. Fixed layouts in user_system.h. */
#define KOS_SC_RTC_INFO         27
#define KOS_SC_MEMORY_INFO      28
#define KOS_SC_HARDWARE_INFO    29
#define KOS_SC_PCI_ENTRY        30

/* Per-UID process monitor and bounded sleep (29–30: hardware inventory). */
#define KOS_SC_PROCESS_LIST     31
#define KOS_SC_SLEEP_TICKS      32
#define KOS_SC_PING_START       33
#define KOS_SC_PING_POLL        34
#define KOS_SC_TRACE_START      35
#define KOS_SC_UPTIME          36
#define KOS_SC_MAC_STATUS       37

/* The 3D device behind <kos/gfx3d.h>. Layouts in libgfx3d/g3d_user.h. */
#define KOS_SC_G3D_QUERY       38
#define KOS_SC_G3D_OPEN        39
#define KOS_SC_G3D_CLOSE       40
#define KOS_SC_G3D_CLEAR       41
#define KOS_SC_G3D_DRAW        42
#define KOS_SC_G3D_PRESENT     43
#define KOS_SC_FILE_READ_AT    44
#define KOS_SC_AUDIO_DRAIN     45
#define KOS_SC_TOP_PANEL       46
#define KOS_SC_TRUSTED_UTC     47
/* Experimental fixture only; normal images return E_OPERATION. */
#define KOS_SC_DNS_START       50
#define KOS_SC_DNS_POLL        51
#define KOS_SC_DNS_CLOSE       52
#define KOS_SC_DNS_TAKE        88
#define KOS_SC_DNS_MAX_NAME   254
#define KOS_SC_READ_AT_BYTES   4096
#define KOS_SC_READ_AT_SIZE    16

/* Opcode 47 is reserved for TRUSTED_UTC. */
#define KOS_SC_ENTROPY         48
#define KOS_SC_ENTROPY_MAX     64u

/* Provisional IPv4 TCP connect. EBX IPv4 in dotted-octet order (127.0.0.1
   is 0x7f000001), ECX destination port, EDX timeout in ms. A positive handle
   means queued, not connected. Only the opted-in loopback pilot implements it. */
#define KOS_SC_TCP_CONNECT_IPV4 82
#define KOS_SC_TCP_WRITE        83
#define KOS_SC_TCP_READ         84
#define KOS_SC_TCP_POLL         85
#define KOS_SC_TCP_CLOSE        86
#define KOS_SC_TCP_CANCEL       87
#define KOS_SC_TCP_LISTEN_IPV4  89
#define KOS_SC_TCP_ACCEPT       90
/* Typed copy-only reply; restricted renderer role only. */
#define KOS_SC_WEB_RENDER_REPLY 91

/* One-shot exec request of the verified run-kcc-user frontend (#415).
   No UID, grants, arbitrary file handles or kernel pointers in the request. */
#define KOS_SC_EXEC_REQUEST     96
/* Exact target and operation bound by the verified /bin launcher. */
#define KOS_SC_PROCESS_CONTROL  92
#define KOS_SC_E1000_STATS      93
#define KOS_SC_CPU_SAMPLE       94
#define KOS_SC_CPU_RECORD       95
#define KOS_SC_CPU_LOAD_STEP    97
#define KOS_SC_CPU_ADMIN        98
#define KOS_SC_GPU_REPORT       99
#define KOS_SC_GPU_COMPUTE     100
/* Public display metadata only; no physical address, handles or pixels. */
#define KOS_SC_DISPLAY_INFO     101
#define KOS_SC_CURSOR_CONTROL   102
#define KOS_SC_MOUSE_INFO        103
#define KOS_SC_MOUSE_CALIBRATE   104
#define KOS_SC_AUDIO_DEVICE_INFO 105
#define KOS_SC_PIPE_CATALOG      106
#define KOS_SC_MQ_CATALOG        107
#define KOS_SC_MQ_SEND           108
#define KOS_SC_MQ_RECEIVE        109
/* 107-109: message queue catalog/send/receive. Self identity only. */
#define KOS_SC_SELF_IDENTITY     110
#define KOS_SC_ACCOUNT_ADMIN     111
/* Scheduler counters per CPU, read only (#320, kos/sched_stats.h) */
#define KOS_SC_SCHED_STATS       112
/* Hardware inventory record (#333, kos/hw_inventory.h): identifiers only to
   UID 0 with an explicit request, decided by the kernel. */
#define KOS_SC_HW_INVENTORY      113
/* x86-64 only so far (#385, kos/user_syscall64.h): create a process from a
   built-in program and wait for a child. The i386 kernel answers E_OPERATION. */
#define KOS_SC_SPAWN             114
#define KOS_SC_WAIT              115
/* 116: x86-64 CPU_INFO (#387): number reserved; not served by the i386 kernel yet */
#define KOS_SC_CPU_INFO          116
/* x86-64 only so far (#389, kos/user_syscall64.h). CHDIR: RDI path; the
   process's working directory (PROCESS_INFO's cwd) becomes that directory.
   EXEC: RDI a kos_user_exec_request_t whose argv[0] is a program file on the
   volume (relative to cwd), RSI = its size (264); the child's pid, then WAIT.
   The i386 kernel answers E_OPERATION. */
#define KOS_SC_CHDIR             117
#define KOS_SC_EXEC              118
/* The protected TLS certificate store (#620): /bin/webserver.uelf only,
   for what its trusted launch authorized. kos/cert_store.h */
#define KOS_SC_CERT_STORE        119
#define KOS_SC_IDENTITY_NAME      32
#define KOS_SC_IDENTITY_SIZE      44

/* Dedicated browser-renderer IPC block; keep 102–105 and BIN IPC stable. */
#define KOS_SC_WEB_IPC_OPEN       128
#define KOS_SC_WEB_IPC_SEND       129
#define KOS_SC_WEB_IPC_RECV       130
#define KOS_SC_WEB_IPC_FRAME      131
#define KOS_SC_CONTROL_KILL      1u
#define KOS_SC_CONTROL_SUSPEND   2u
#define KOS_SC_CONTROL_RESUME    3u
#define KOS_SC_EXEC_ARGS       256
#define KOS_SC_EXEC_MAX_ARGS    15
#define KOS_SC_EXEC_ARG_BYTES  128

#define KOS_SC_OK                0
#define KOS_SC_E_CONTEXT        (-1)
#define KOS_SC_E_FORMAT         (-8)   /* not a program it can run (ENOEXEC; x86-64 SPAWN, #386) */
#define KOS_SC_E_HANDLE         (-9)
#define KOS_SC_E_NOT_FOUND      (-2)
#define KOS_SC_E_IO             (-5)
#define KOS_SC_E_AGAIN          (-11)
#define KOS_SC_E_ACCESS         (-13)
#define KOS_SC_E_EXISTS         (-17)
#define KOS_SC_E_IS_DIR         (-21)
#define KOS_SC_E_TOO_LONG       (-36)
#define KOS_SC_E_UNSUPPORTED    (-95)
#define KOS_SC_E_ADDRESS        (-14)
#define KOS_SC_E_ARGUMENT       (-22)
#define KOS_SC_E_MEMORY         (-12)
#define KOS_SC_E_UNAVAILABLE    (-19)
#define KOS_SC_E_CAPACITY       (-28)
#define KOS_SC_E_OPERATION      (-38)
#define KOS_SC_E_VERSION        (-93)
#define KOS_SC_E_TIMEOUT       (-110)
#define KOS_SC_E_CONNREFUSED   (-111) /* verified reset while connecting (diagnostic profile) */
#define KOS_SC_E_CANCELLED     (-125)

#ifndef __ASSEMBLER__
#include <lib/libc/stdint.h>

#define KOS_SC_ENCODE(v, op)    ((((uint32_t)(v) & 0xFFFFu) << 16) | ((uint32_t)(op) & 0xFFFFu))

/* A validated flat argument vector is exact: no reparsing, trailing data
   or embedded extra tokens. Empty arguments are allowed except argv[0]. */
typedef struct kos_user_exec_request {
    uint32_t argc;
    uint32_t bytes;
    char argv[KOS_SC_EXEC_ARGS];
} kos_user_exec_request_t;

/* Positioned read on an owned read handle. len=0 queries size only.
   Does not change the sequential position. */
typedef struct kos_user_read_at {
    uint32_t offset;
    uint32_t buffer;
    uint32_t len;
    uint32_t file_size;
} kos_user_read_at_t;

typedef struct kos_user_abi_info {
    uint32_t size;
    uint32_t version;
    uint32_t max_copy;
    uint32_t reserved;
} kos_user_abi_info_t;

typedef struct kos_user_process_info {
    uint32_t size;
    uint32_t pid;
    uint32_t parent_thread;
    uint32_t uid;
    uint32_t gid;
    char cwd[KOS_SC_CWD_CAPACITY];
} kos_user_process_info_t;

/* Copy-only identity of the calling process, never an account lookup. */
typedef struct kos_user_identity {
    uint32_t size, uid, gid;
    char name[KOS_SC_IDENTITY_NAME];
} kos_user_identity_t;

typedef struct kos_user_dirent {
    uint32_t size;
    uint32_t flags;
    char name[768];
} kos_user_dirent_t;

#ifdef __cplusplus
static_assert(sizeof(kos_user_identity_t) == KOS_SC_IDENTITY_SIZE, "Ring 3 identity layout");
static_assert(sizeof(kos_user_exec_request_t) == 264, "Ring 3 exec request layout");
static_assert(sizeof(kos_user_dirent_t) == KOS_SC_DIRENT_SIZE, "Ring 3 dirent layout");
static_assert(sizeof(kos_user_abi_info_t) == KOS_SC_ABI_INFO_SIZE, "Ring 3 ABI info layout");
static_assert(sizeof(kos_user_process_info_t) == KOS_SC_PROCESS_INFO_SIZE, "Ring 3 process info layout");
#else
_Static_assert(sizeof(kos_user_identity_t) == KOS_SC_IDENTITY_SIZE, "Ring 3 identity layout");
_Static_assert(sizeof(kos_user_exec_request_t) == 264, "Ring 3 exec request layout");
_Static_assert(sizeof(kos_user_dirent_t) == KOS_SC_DIRENT_SIZE, "Ring 3 dirent layout");
_Static_assert(sizeof(kos_user_abi_info_t) == KOS_SC_ABI_INFO_SIZE, "Ring 3 ABI info layout");
_Static_assert(sizeof(kos_user_process_info_t) == KOS_SC_PROCESS_INFO_SIZE, "Ring 3 process info layout");
#endif

/* Arguments are pointer-sized (#389): a user address passes whole on both
   ABIs; never cast a pointer to uint32_t for a call. */
#if defined(__i386__) && !defined(__kcc__)
#define KOS_SC_STRINGIFY_I(value) #value
#define KOS_SC_STRINGIFY(value) KOS_SC_STRINGIFY_I(value)
static inline int32_t kos_user_syscall3(uint32_t selector, uintptr_t arg0,
                                       uintptr_t arg1, uintptr_t arg2) {
    __asm__ volatile ("int $" KOS_SC_STRINGIFY(KOS_SC_VECTOR)
                      : "+a"(selector) : "b"(arg0), "c"(arg1), "d"(arg2) : "memory", "cc");
    return (int32_t)selector;
}
#undef KOS_SC_STRINGIFY
#undef KOS_SC_STRINGIFY_I
#elif defined(__x86_64__) && !defined(__kcc__) && !defined(KOS64_KERNEL)
/* The x86-64 ABI (kos/user_syscall64.h): RAX selector, RDI RSI RDX; the
   64-bit result, whose errors fit the 32 bits returned here */
#define KOS_SC_STRINGIFY_I(value) #value
#define KOS_SC_STRINGIFY(value) KOS_SC_STRINGIFY_I(value)
static inline int32_t kos_user_syscall3(uint32_t selector, uintptr_t arg0,
                                       uintptr_t arg1, uintptr_t arg2) {
    uint64_t rax = selector;
    __asm__ volatile ("int $" KOS_SC_STRINGIFY(KOS_SC_VECTOR)
                      : "+a"(rax) : "D"(arg0), "S"(arg1), "d"(arg2) : "memory", "cc");
    return (int32_t)(int64_t)rax;
}
#undef KOS_SC_STRINGIFY
#undef KOS_SC_STRINGIFY_I
#endif
#endif
#endif
