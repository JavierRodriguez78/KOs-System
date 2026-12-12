#ifndef KOS_LIBC_PROC_H
#define KOS_LIBC_PROC_H

/* Threads, processors, full-screen terminal output and sleeping for
   applications (top, smpbench, ...). Plain C, shared by the kernel and the
   apps. */

#include <lib/libc/stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KOS_PROC_RUNNING    0
#define KOS_PROC_READY      1
#define KOS_PROC_BLOCKED    2
#define KOS_PROC_SLEEPING   3
#define KOS_PROC_SUSPENDED  4
#define KOS_PROC_ZOMBIE     5

#define KOS_PROC_F_SYSTEM   0x01   /* kernel / service thread */
#define KOS_PROC_F_CURRENT  0x02   /* the thread asking */

#define KOS_PROC_TIMER_HZ   100    /* runtime unit: timer ticks */

typedef struct kos_proc {
    uint32_t tid;            /* thread id */
    uint32_t pid;            /* process id of user programs, 0 otherwise */
    uint32_t parent;         /* thread that created it, 0 if none */
    uint32_t runtime;        /* CPU time used, in timer ticks */
    uint32_t stack_size;     /* bytes */
    uint32_t disk_read_kb;   /* filesystem I/O done by the thread */
    uint32_t disk_write_kb;
    uint8_t  state;          /* KOS_PROC_* */
    uint8_t  priority;       /* 0 critical, 1 high, 2 normal, 3 low, 4 idle */
    uint8_t  type;           /* kernel thread type */
    uint8_t  flags;          /* KOS_PROC_F_* */
    char     name[24];
    uint8_t  cpu;            /* CPU it runs / last ran on */
    int8_t   affinity;       /* CPU it may run on, -1 = any */
    uint8_t  reserved[2];
} kos_proc_t;

#define KOS_PROC_OP_KILL      1
#define KOS_PROC_OP_SUSPEND   2
#define KOS_PROC_OP_RESUME    3
#define KOS_PROC_OP_PRIORITY  4   /* arg: new priority 1..4 */

/* Fill out[] with up to max threads; returns how many. */
int32_t kos_proc_list(kos_proc_t* out, int32_t max);
/* Act on a thread; returns 0 on success, -1 refused (protected thread),
   -2 not found / failed. */
int32_t kos_proc_control(uint32_t tid, int32_t op, int32_t arg);
/* Sleep the calling thread. */
void kos_sleep_ms(uint32_t ms);
/* Size of the terminal the program writes to (80x25 in text mode). */
void kos_term_size(uint32_t* cols, uint32_t* rows);
/* Replace the terminal's screen with cols x rows cells, each (attr << 8) | ch,
   attr = (bg << 4) | fg in the 16 VGA colours. The cursor is hidden; call
   kos_clear() when done. */
void kos_term_screen(const uint16_t* cells, uint32_t cols, uint32_t rows);

/* ---- Processors -------------------------------------------------------- */

typedef struct kos_cpu {
    uint32_t busy_ticks;     /* timer ticks spent running threads */
    uint32_t idle_ticks;     /* timer ticks spent idle */
    uint8_t  online;
    uint8_t  apic_id;
    uint8_t  reserved[2];
} kos_cpu_t;

/* Processors running threads (>= 1). */
int32_t kos_cpu_count(void);
/* Per-CPU time counters for up to max CPUs; returns how many. */
int32_t kos_cpu_stats(kos_cpu_t* out, int32_t max);

/* ---- Worker threads ----------------------------------------------------- */

#define KOS_CPU_ANY (-1)

typedef void (*kos_thread_fn)(void* arg);

/* Run fn(arg) in a new thread, on CPU `cpu` or on any (KOS_CPU_ANY), in
   parallel with the caller. Returns its thread id, 0 on failure. The worker
   must only compute (and use the atomics below): printing, files and the
   network are for the main thread. Workers still running when the program
   ends are terminated. */
uint32_t kos_thread_create(kos_thread_fn fn, void* arg, int32_t cpu);
/* Wait for a worker to finish. Returns 0, or -1 if the id is unknown. */
int32_t kos_thread_join(uint32_t tid);

/* Atomic helpers usable from several CPUs at once. */
static inline uint32_t kos_atomic_add(volatile uint32_t* p, uint32_t v) {
    __asm__ __volatile__("lock; xaddl %0, %1" : "+r"(v), "+m"(*p) :: "memory");
    return v;                                  /* value before the addition */
}
static inline uint32_t kos_atomic_xchg(volatile uint32_t* p, uint32_t v) {
    __asm__ __volatile__("xchgl %0, %1" : "+r"(v), "+m"(*p) :: "memory");
    return v;
}

#ifdef __cplusplus
}
#endif

#endif
