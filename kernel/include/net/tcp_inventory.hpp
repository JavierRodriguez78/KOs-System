#pragma once
#include <kos/user_tcp_inventory.h>

namespace kos::net {
// Only the worker provides rows and owner UIDs. It republishes a bounded
// snapshot under an external lock; readers receive copied values.
class TcpInventory {
public:
    static constexpr uint32_t Kernel = 0xffffffffu;
    void clear() { *this = {}; }

    bool add(uint32_t owner, const kos_user_tcp_row_t& row) {
        if (count_ == KOS_TCP_INVENTORY_CAPACITY || !row.local_ipv4 || !row.local_port ||
            (row.state != KOS_TCP_LISTENING && row.state != KOS_TCP_ESTABLISHED &&
             row.state != KOS_TCP_CLOSE_WAIT)) return false;
        if (row.state == KOS_TCP_LISTENING ?
            (row.remote_ipv4 || row.remote_port || row.receive_bytes || row.send_bytes) :
            (!row.remote_ipv4 || !row.remote_port)) return false;
        entries_[count_++] = {owner, row};
        return true;
    }

    kos_user_tcp_inventory_t visible(uint32_t uid) const {
        kos_user_tcp_inventory_t out{};
        out.size = sizeof(out);
        if (uid == Kernel) return out; // no authenticated process
        for (unsigned i = 0; i < count_; ++i) {
            const auto& entry = entries_[i];
            if (uid == 0 || uid == entry.owner) out.rows[out.count++] = entry.row;
        }
        return out;
    }

private:
    struct Entry { uint32_t owner; kos_user_tcp_row_t row; };
    Entry entries_[KOS_TCP_INVENTORY_CAPACITY]{};
    unsigned count_{};
};
}
