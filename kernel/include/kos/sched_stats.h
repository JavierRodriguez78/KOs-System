#ifndef KOS_SCHED_STATS_H
#define KOS_SCHED_STATS_H
#include <kos/user_syscall.h>

/* Scheduler counters per CPU (#320), read only. Cumulative since boot: a
   measurement takes the difference of two readings (counters wrap). No task
   IDs, names, pointers or controls: counts of threads and events only.
   kernel/docs/smp.md describes every field. */
#define KOS_SCHED_STATS_VERSION 1u
#define KOS_SCHED_STATS_SLOTS   16u
#define KOS_SCHED_STATS_SIZE    1456u

#define KOS_SCHED_CPU_ABSENT    0u   /* not listed by the firmware */
#define KOS_SCHED_CPU_DETECTED  1u   /* listed, but not scheduling (not started or failed) */
#define KOS_SCHED_CPU_ONLINE    2u

/* What a CPU runs at the reading */
#define KOS_SCHED_RUN_IDLE           0u
#define KOS_SCHED_RUN_PINNED_KERNEL  1u
#define KOS_SCHED_RUN_PINNED_PROGRAM 2u
#define KOS_SCHED_RUN_FREE_KERNEL    3u
#define KOS_SCHED_RUN_FREE_PROGRAM   4u

typedef struct kos_sched_core {
    uint32_t state;                   /* KOS_SCHED_CPU_* */
    uint32_t busy_ticks, idle_ticks;  /* timer ticks: the view top and cpustat use */
    uint32_t halted_lo, halted_hi;    /* TSC cycles halted in the idle loop: measured, not sampled */
    uint32_t switches;                /* context switches on this CPU */
    uint32_t runs;                    /* of them, to a thread other than its idle thread */
    uint32_t migrations_in;           /* runs of a thread that last ran on another CPU */
    uint32_t ready_samples;           /* ticks at which the ready queues were counted */
    uint32_t ready_eligible;          /* sum over them: ready threads this CPU may run */
    uint32_t ready_pinned;            /* sum: ready threads only this CPU may run */
    uint32_t stranded;                /* sum, at idle ticks: ready threads this CPU may not run */
    uint32_t wake_local;              /* threads this CPU made ready that may run on it */
    uint32_t wake_remote;             /* threads this CPU made ready that must run elsewhere */
    uint32_t ipi_sent, ipi_received;  /* wake-up IPIs (vector 0x41) */
    uint32_t affinity_moves;          /* threads that left it for their affinity (kernel services: CPU 0) */
    uint32_t handovers;               /* free threads preempted here, placed on a less loaded CPU (#323) */
    uint32_t pinned_kernel;           /* now: live kernel threads only this CPU may run (idle thread not counted) */
    uint32_t pinned_program;          /* now: same, threads of programs (own address space) */
    uint32_t running;                 /* now: KOS_SCHED_RUN_* */
    uint32_t placed;                  /* ready threads placed on this CPU (#322; was reserved, 0) */
} kos_sched_core_t;

typedef struct kos_sched_stats {
    uint32_t size, version;
    uint32_t detected, online, online_mask;
    uint32_t tick;                    /* PIT ticks (100 Hz) at the reading */
    uint32_t tsc_lo, tsc_hi;          /* TSC at the reading: halted cycles over its difference */
    uint32_t free_kernel, free_program;  /* now: live threads any CPU may run */
    uint32_t ready_now;               /* now: threads in the ready queues */
    uint32_t threads;                 /* now: live threads, idle threads included */
    kos_sched_core_t core[KOS_SCHED_STATS_SLOTS];
} kos_sched_stats_t;

#ifdef __cplusplus
static_assert(sizeof(kos_sched_stats_t) == KOS_SCHED_STATS_SIZE, "scheduler statistics ABI");
#else
_Static_assert(sizeof(kos_sched_stats_t) == KOS_SCHED_STATS_SIZE, "scheduler statistics ABI");
#endif
#if defined(__kcc__)
#define kos_user_sched_stats(out) __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_SCHED_STATS), (uint32_t)(out),KOS_SCHED_STATS_SIZE,0)
#elif defined(__i386__)
static inline int32_t kos_user_sched_stats(kos_sched_stats_t* out) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_SCHED_STATS),
                             (uint32_t)(uintptr_t)out,sizeof(*out),0);
}
#endif
#endif
