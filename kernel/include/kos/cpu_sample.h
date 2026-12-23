#ifndef KOS_CPU_SAMPLE_H
#define KOS_CPU_SAMPLE_H
#include <kos/user_syscall.h>

#define KOS_CPU_SAMPLE_VERSION 1u
#define KOS_CPU_SAMPLE_SIZE 440u
#define KOS_CPU_SAMPLE_SLOTS 16u
#define KOS_CPU_SAMPLE_HISTORY 64u
#define KOS_CPU_SAMPLE_NONE 0xffffffffu
#define KOS_CPU_RECORD_MAX_S 3600u

typedef struct kos_cpu_core_sample {
    uint32_t busy_ticks, idle_ticks, background_ticks, cpu_permille, background_permille;
} kos_cpu_core_sample_t;

// Fixed, versioned projection: no task IDs, names, pointers, input content,
// APIC IDs, CR3 or scheduler controls. valid_mask marks measured core windows;
// detected but offline cores have no numbers. All tick counts are deltas.
typedef struct kos_cpu_sample {
    uint32_t size, version, history_count, seq;
    uint32_t end_us_lo, end_us_hi, window_us, complete;
    uint32_t cpus, ticks, cpu_permille, ready_tasks;
    uint32_t input_events, input_dropped, input_p50_us, input_p95_us, input_max_us;
    uint32_t frames, frame_us, ram_free_kib, ram_total_kib;
    uint32_t background_ticks, background_permille, background_units;
    int32_t quota_permille;
    uint32_t cost_us, detected, online_mask, valid_mask, reserved;
    kos_cpu_core_sample_t core[KOS_CPU_SAMPLE_SLOTS];
} kos_cpu_sample_t;

#ifdef __cplusplus
static_assert(sizeof(kos_cpu_sample_t) == KOS_CPU_SAMPLE_SIZE, "CPU telemetry ABI");
#else
_Static_assert(sizeof(kos_cpu_sample_t) == KOS_CPU_SAMPLE_SIZE, "CPU telemetry ABI");
#endif
#if defined(__kcc__)
#define kos_user_cpu_sample(out,seq) __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_SAMPLE), (uint32_t)(out),KOS_CPU_SAMPLE_SIZE,(seq))
#elif defined(__i386__)
static inline int32_t kos_user_cpu_sample(kos_cpu_sample_t* out, uint32_t seq) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_CPU_SAMPLE),
                            (uint32_t)(uintptr_t)out,sizeof(*out),seq);
}
#endif
#endif
