#ifndef KOS_E1000_STATS_H
#define KOS_E1000_STATS_H
#include <kos/user_syscall.h>

// Versioned software counters. Never include a register, descriptor,
// ring index, MAC, address, payload, pointer or DMA information.
#define KOS_E1000_STATS_VERSION 1u
#define KOS_E1000_STATS_SIZE 100u
#define KOS_E1000_ACTIVE 1u
#define KOS_E1000_LINK_UP 2u

typedef struct kos_e1000_stats {
    uint32_t size, version, flags, reserved;
    uint32_t generation, link_down, link_up, tx_unavailable;
    uint32_t watchdog, resets, reset_failures, tx_canceled;
    uint32_t tx_queued, tx_reclaimed, tx_full, tx_invalid, tx_errors, tx_pending;
    uint32_t rx_delivered, rx_bad_length, rx_descriptor_error, rx_fragmented;
    uint32_t rx_processed, rx_ring_pressure, rx_missed;
} kos_e1000_stats_t;

#ifdef __cplusplus
static_assert(sizeof(kos_e1000_stats_t) == KOS_E1000_STATS_SIZE, "e1000 software statistics ABI");
#else
_Static_assert(sizeof(kos_e1000_stats_t) == KOS_E1000_STATS_SIZE, "e1000 software statistics ABI");
#endif
#if defined(__kcc__)
#define kos_user_e1000_stats(out) __builtin_kos_syscall(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_E1000_STATS), \
                    (uint32_t)(out),KOS_E1000_STATS_SIZE,KOS_E1000_STATS_VERSION)
#elif defined(__i386__)
static inline int32_t kos_user_e1000_stats(kos_e1000_stats_t* out) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION,KOS_SC_E1000_STATS),
                    (uint32_t)(uintptr_t)out,sizeof(*out),KOS_E1000_STATS_VERSION);
}
#endif
#endif
