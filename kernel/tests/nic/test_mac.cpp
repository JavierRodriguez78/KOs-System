#include <net/nic.hpp>
#include <cassert>
#include <cstring>

namespace {
bool accept = true;
int applied = 0;
uint8_t hardware[6];
bool set_mac(const uint8_t mac[6]) {
    ++applied;
    if (!accept) return false;
    std::memcpy(hardware, mac, 6);
    return true;
}
}

int main() {
    const uint8_t original[] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
    const uint8_t session[] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
    const uint8_t multicast[] = {0x03, 0x11, 0x22, 0x33, 0x44, 0x55};
    const uint8_t zero[6]{};
    uint8_t result[6];
    assert(!kos_nic_get_mac(result) && !kos_nic_get_original_mac(result));
    assert(!kos_nic_apply_mac(session));
    kos_nic_register_mac(original, set_mac);
    assert(kos_nic_get_mac(result) && std::memcmp(result, original, 6) == 0);
    assert(!kos_nic_apply_mac(multicast) && !kos_nic_apply_mac(zero) && !applied);
    assert(kos_nic_apply_mac(session) && std::memcmp(hardware, session, 6) == 0);
    assert(kos_nic_get_mac(result) && std::memcmp(result, session, 6) == 0);
    assert(kos_nic_get_original_mac(result) && std::memcmp(result, original, 6) == 0);
    accept = false;
    assert(!kos_nic_apply_mac(original));
    assert(kos_nic_get_mac(result) && std::memcmp(result, session, 6) == 0);
    accept = true;
    assert(kos_nic_apply_mac(original) && std::memcmp(hardware, original, 6) == 0);
    char text[18];
    kos_nic_format_mac(hardware, text);
    assert(std::strcmp(text, "52:54:00:12:34:56") == 0);
}
