#pragma once
#include <kos/e1000_stats.h>

namespace kos::lib {
    // Explicit projection; the driver's internal structure is never copied
    // as bytes, so padding, future fields and pointers cannot leak.
    template<typename Health, typename Tx, typename Rx>
    constexpr kos_e1000_stats_t MakeE1000Stats(bool active, const Health& h, const Tx& tx, const Rx& rx) {
        kos_e1000_stats_t out{};
        out.size = sizeof(out);
        out.version = KOS_E1000_STATS_VERSION;
        if (!active) return out;
        out.flags = KOS_E1000_ACTIVE | (h.online ? KOS_E1000_LINK_UP : 0u);
        out.generation = h.generation;
        out.link_down = h.link_down;
        out.link_up = h.link_up;
        out.tx_unavailable = h.tx_unavailable;
        out.watchdog = h.watchdog;
        out.resets = h.resets;
        out.reset_failures = h.reset_failures;
        out.tx_canceled = h.tx_canceled;
        out.tx_queued = tx.queued;
        out.tx_reclaimed = tx.reclaimed;
        out.tx_full = tx.full;
        out.tx_invalid = tx.invalid;
        out.tx_errors = tx.errors;
        out.tx_pending = tx.pending;
        out.rx_delivered = rx.delivered;
        out.rx_bad_length = rx.bad_length;
        out.rx_descriptor_error = rx.descriptor_error;
        out.rx_fragmented = rx.fragmented;
        out.rx_processed = rx.processed;
        out.rx_ring_pressure = rx.ring_pressure;
        out.rx_missed = rx.missed;
        return out;
    }
}
