#ifndef KOS_SLEEP_COMMAND_H
#define KOS_SLEEP_COMMAND_H
#include <kos/user_syscall.h>
#define KOS_SLEEP_MAX_MS 60000u

// Decimal milliseconds exactly; no signs, trailing text or overflow.
static inline int kos_sleep_parse_ms(const char* text, uint32_t* ms) {
    if (!text || !*text || !ms) return 0;
    uint32_t value = 0;
    for (unsigned n = 0; text[n]; ++n) {
        const char ch = text[n];
        if (n >= 10 || ch < '0' || ch > '9') return 0;
        const uint32_t digit = (uint32_t)(ch-'0');
        if (value > (KOS_SLEEP_MAX_MS-digit)/10u) return 0;
        value = value*10u+digit;
    }
    *ms = value;
    return 1;
}

// The 100 Hz tick may already be partway through when sleep begins.
// Round up and add one tick of phase margin; zero is a true no-op.
static inline uint32_t kos_sleep_ticks(uint32_t ms) {
    return ms ? (ms+9u)/10u+1u : 0u;
}
#endif
