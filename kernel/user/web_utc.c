#include "web_utc.h"

uint32_t kos_web_utc_for_certificates(kos_web_utc_window* out) {
    if (!out) return KOS_UTC_RTC_INVALID;
    out->earliest = out->latest = 0;
    /* RTC update-in-progress or a concurrent sampler can deny an otherwise
     * valid observation. Request a fresh kernel sample on a later tick;
     * never reuse stale UTC or retry a permanent policy failure. */
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        kos_user_utc_info_t clock = {0};
        int32_t rc = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TRUSTED_UTC),
            (uint32_t)(uintptr_t)&clock, sizeof(clock), 0);
        if (rc < 0 || clock.size != sizeof(clock) || clock.reserved) return KOS_UTC_RTC_INVALID;
        if (clock.status == KOS_UTC_TRUSTED) {
            if (!clock.uncertainty_seconds || clock.unix_seconds < clock.uncertainty_seconds ||
                clock.unix_seconds > ~(uint64_t)0 - clock.uncertainty_seconds) return KOS_UTC_RTC_INVALID;
            out->earliest = clock.unix_seconds - clock.uncertainty_seconds;
            out->latest = clock.unix_seconds + clock.uncertainty_seconds;
            return KOS_UTC_TRUSTED;
        }
        if (clock.status != KOS_UTC_BUSY && clock.status != KOS_UTC_RTC_INVALID)
            return clock.status;
        // Refuse inconsistent error snapshots, including any purported time.
        if (clock.unix_seconds || clock.uncertainty_seconds) return KOS_UTC_RTC_INVALID;
        if (attempt == 3 || kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS),
                                              1, 0, 0) < 0) return clock.status;
    }
    return KOS_UTC_RTC_INVALID;
}

const char* kos_web_utc_error(uint32_t status) {
    switch (status) {
    case KOS_UTC_TRUSTED: return 0;
    case KOS_UTC_NOT_CONFIGURED: return "HTTPS blocked: no trusted UTC reference";
    case KOS_UTC_DRIFT: return "HTTPS blocked: RTC skew or rollback";
    case KOS_UTC_EXPIRED: return "HTTPS blocked: UTC reference expired";
    case KOS_UTC_BUSY: return "HTTPS blocked: UTC sample busy";
    default: return "HTTPS blocked: RTC invalid or unavailable";
    }
}
