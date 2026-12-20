#include <net/tcp_inventory.hpp>
#define CHECK(x) do { if (!(x)) return __LINE__; } while (0)
int main() {
    using kos::net::TcpInventory;
    TcpInventory inventory;
    constexpr uint32_t local = 0x0a00024du, peer = 0x0a000202u;
    const kos_user_tcp_row_t passive{KOS_TCP_LISTENING, local, 0, 19010, 0, 0, 0};
    const kos_user_tcp_row_t a{KOS_TCP_ESTABLISHED, local, peer, 19010, 25070, 32, 3};
    auto b = a;
    b.remote_port = 25071;
    CHECK(inventory.add(TcpInventory::Kernel, passive));
    CHECK(inventory.add(21, a));
    CHECK(inventory.add(22, b));
    CHECK(inventory.visible(0).count == 3);
    auto alpha = inventory.visible(21);
    auto beta = inventory.visible(22);
    CHECK(alpha.count == 1 && beta.count == 1);
    CHECK(alpha.rows[0].remote_port == a.remote_port && beta.rows[0].remote_port == b.remote_port);
    CHECK(alpha.rows[0].receive_bytes == 32 && !alpha.rows[1].state);
    CHECK(inventory.visible(23).count == 0 && inventory.visible(TcpInventory::Kernel).count == 0);
    auto malformed = passive;
    malformed.remote_port = 1;
    CHECK(!inventory.add(21, malformed));
    CHECK(inventory.add(21, a) && !inventory.add(21, a));
    inventory.clear();
    CHECK(inventory.visible(0).count == 0 && inventory.visible(21).count == 0);
    CHECK(!inventory.visible(0).rows[0].local_port);
    return 0;
}
