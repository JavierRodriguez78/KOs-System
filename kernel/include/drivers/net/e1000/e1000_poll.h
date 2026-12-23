#pragma once

extern "C" {
    // Poll E1000 RX ring for received packets
    void e1000_rx_poll();

    // One-shot E1000 RX hardware register snapshot for diagnostics
    void e1000_rx_snapshot();
}

#ifdef __cplusplus
#include <drivers/net/e1000/e1000.hpp>
namespace kos::drivers::net::e1000 {
bool ReadHealth(E1000Driver::Health& out);
// Read-only cached software statistics; never polls or reclaims descriptors.
bool ReadCounters(E1000Driver::Health& h, E1000Driver::TxStats& tx, E1000Driver::RxStats& rx);
void Service();
}
#endif
