#ifndef KOS_NET_DIAG_FORMAT_H
#define KOS_NET_DIAG_FORMAT_H
#include <kos/e1000_stats.h>

typedef int (*net_diag_emit_fn)(const char*, unsigned);

static int net_diag_valid(const kos_e1000_stats_t* s) {
    return s->size == sizeof(*s) && s->version == KOS_E1000_STATS_VERSION &&
        !s->reserved && !(s->flags & ~(KOS_E1000_ACTIVE | KOS_E1000_LINK_UP)) &&
        (!(s->flags & KOS_E1000_LINK_UP) || (s->flags & KOS_E1000_ACTIVE));
}
static int net_diag_text(net_diag_emit_fn emit, const char* text) {
    unsigned n = 0;
    while (text[n]) ++n;
    return emit(text, n);
}
static int net_diag_num(net_diag_emit_fn emit, uint32_t value) {
    char back[10], text[10]; unsigned n = 0;
    do { back[n++] = (char)('0'+value%10u); value/=10u; } while (value);
    for (unsigned i=0; i<n; ++i) text[i]=back[n-i-1];
    return emit(text,n);
}
static int net_diag_field(net_diag_emit_fn emit, const char* name, uint32_t value) {
    return net_diag_text(emit,name) && net_diag_num(emit,value);
}
static int net_diag_render(const kos_e1000_stats_t* s, int rxonly, net_diag_emit_fn emit) {
    if (!net_diag_valid(s)) return 0;
    if (!(s->flags & KOS_E1000_ACTIVE))
        return net_diag_text(emit,rxonly ? "rxsnap: e1000 inactive\n" : "netstats: e1000 inactive\n");
    if (rxonly && !net_diag_text(emit,"rxsnap: redacted software counters only\n")) return 0;
    if (!net_diag_text(emit,(s->flags & KOS_E1000_LINK_UP) ? "e1000 link up" : "e1000 link down") ||
        !net_diag_field(emit," (down=",s->link_down) ||
        !net_diag_field(emit," up=",s->link_up) || !net_diag_text(emit,")\n")) return 0;
    if (!rxonly) {
        if (!net_diag_field(emit,"TX queued=",s->tx_queued) ||
            !net_diag_field(emit," complete=",s->tx_reclaimed) ||
            !net_diag_field(emit," pending=",s->tx_pending) ||
            !net_diag_field(emit," full=",s->tx_full) ||
            !net_diag_field(emit," invalid=",s->tx_invalid) ||
            !net_diag_field(emit," errors=",s->tx_errors) ||
            !net_diag_field(emit," unavailable=",s->tx_unavailable) ||
            !net_diag_field(emit," canceled=",s->tx_canceled) || !net_diag_text(emit,"\n")) return 0;
    }
    return net_diag_field(emit,"RX delivered=",s->rx_delivered) &&
        net_diag_field(emit," descriptors=",s->rx_processed) &&
        net_diag_field(emit," length=",s->rx_bad_length) &&
        net_diag_field(emit," errors=",s->rx_descriptor_error) &&
        net_diag_field(emit," fragments=",s->rx_fragmented) &&
        net_diag_field(emit," pressure=",s->rx_ring_pressure) &&
        net_diag_field(emit," missed=",s->rx_missed) && net_diag_text(emit,"\n") &&
        net_diag_field(emit,"Snapshot generation=",s->generation) && net_diag_text(emit,"\n") &&
        net_diag_field(emit,"Recovery watchdog=",s->watchdog) &&
        net_diag_field(emit," reset=",s->resets) &&
        net_diag_field(emit," failed=",s->reset_failures) && net_diag_text(emit,"\n");
}
#endif
