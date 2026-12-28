#ifndef KOS_CPU_VIEW_H
#define KOS_CPU_VIEW_H
/* Per-CPU view for top (#325), from two SCHED_STATS readings. Pure: the
   host test includes it. Counts only, as SCHED_STATS: no task of another
   user is revealed. */
#include <kos/sched_stats.h>

#define KOS_CPU_VIEW_UNKNOWN 0xFFFFu

typedef struct kos_cpu_view {
    uint8_t state;     /* KOS_SCHED_CPU_ONLINE, _DETECTED (offline) or _ABSENT */
    uint8_t running;   /* KOS_SCHED_RUN_* at the newer reading */
    uint16_t busy;     /* percent of ticks busy over the interval, or UNKNOWN */
    uint16_t ready;    /* tenths: mean ready threads this CPU may run, or UNKNOWN */
} kos_cpu_view_t;

static int kos_cpu_view_valid(const kos_sched_stats_t* s) {
    return s->size == sizeof(*s) && s->version == KOS_SCHED_STATS_VERSION &&
           s->detected <= KOS_SCHED_STATS_SLOTS && s->online <= s->detected;
}

static uint16_t kos_cpu_view_ratio(uint32_t part, uint32_t total, uint32_t scale) {
    if (!total) return KOS_CPU_VIEW_UNKNOWN;
    while (total > 0x000FFFFFu) { total >>= 1; part >>= 1; }
    if (!total) return KOS_CPU_VIEW_UNKNOWN;
    const uint32_t value = part * scale / total;
    return value < KOS_CPU_VIEW_UNKNOWN ? (uint16_t)value : (uint16_t)(KOS_CPU_VIEW_UNKNOWN - 1u);
}

/* Fills one entry per CPU the firmware listed and returns how many. before
   may be 0 or invalid (first sample): rates are then UNKNOWN. A CPU that
   was offline at either reading has no rates. */
static unsigned kos_cpu_view(const kos_sched_stats_t* before, const kos_sched_stats_t* now,
                             kos_cpu_view_t* out) {
    if (!kos_cpu_view_valid(now)) return 0;
    const int compare = before && kos_cpu_view_valid(before) && before->tick != now->tick;
    for (unsigned i = 0; i < now->detected; ++i) {
        const kos_sched_core_t* c = &now->core[i];
        out[i].state = (uint8_t)(c->state <= KOS_SCHED_CPU_ONLINE ? c->state : KOS_SCHED_CPU_ABSENT);
        out[i].running = (uint8_t)c->running;
        out[i].busy = out[i].ready = KOS_CPU_VIEW_UNKNOWN;
        if (c->state != KOS_SCHED_CPU_ONLINE || !compare ||
            before->core[i].state != KOS_SCHED_CPU_ONLINE) continue;
        const kos_sched_core_t* b = &before->core[i];
        const uint32_t busy = c->busy_ticks - b->busy_ticks, idle = c->idle_ticks - b->idle_ticks;
        out[i].busy = kos_cpu_view_ratio(busy, busy + idle, 100u);
        if (out[i].busy != KOS_CPU_VIEW_UNKNOWN && out[i].busy > 100u) out[i].busy = 100u;
        out[i].ready = kos_cpu_view_ratio(c->ready_eligible - b->ready_eligible,
                                          c->ready_samples - b->ready_samples, 10u);
    }
    return now->detected;
}

/* "12.3" style text for tenths, "--" when unknown; returns the end. */
static char* kos_cpu_view_tenths(char* dst, uint16_t tenths) {
    if (tenths == KOS_CPU_VIEW_UNKNOWN) { *dst++ = '-'; *dst++ = '-'; return dst; }
    char digits[6]; unsigned n = 0; unsigned whole = tenths / 10u;
    do { digits[n++] = (char)('0' + whole % 10u); whole /= 10u; } while (whole);
    while (n) *dst++ = digits[--n];
    *dst++ = '.'; *dst++ = (char)('0' + tenths % 10u);
    return dst;
}
#endif
