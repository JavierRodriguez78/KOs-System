#pragma once
#include <common/types.hpp>

namespace kos::net {
using namespace kos::common;
// Lab-only profile. This is a fixed test endpoint, not authorization for the
// public Internet or authentication of a peer on an untrusted LAN.
constexpr bool PrivateClientEndpoint(uint32_t ip, uint32_t port) {
    return ip == 0x0a000264u && (port == 19000u || port == 19001u);
}
constexpr bool PrivateClientLink(uint32_t ip, uint32_t mask, uint32_t gateway) {
    return (ip == 0x0a00024du || ip == 0x0a00020fu) &&
        mask == 0xffffff00u && gateway == 0x0a000202u;
}
constexpr uint32_t ClientWord(const uint8_t* b) {
    return (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) |
        (uint32_t(b[2]) << 8) | b[3];
}
constexpr uint16_t ClientPort(const uint8_t* b) {
    return uint16_t((unsigned(b[0]) << 8) | b[1]);
}
constexpr bool ClientPacketShape(const uint8_t* b, unsigned len) {
    // No IPv4 options or fragments, malformed IP length or undersized TCP header.
    if (!b || len < 40 || b[0] != 0x45 || b[9] != 6 ||
        ClientPort(b + 2) != len || (ClientPort(b + 6) & 0xbfffu) ||
        (b[32] >> 4) < 5 || 20u + unsigned(b[32] >> 4) * 4u > len) return false;
    return true;
}
constexpr bool PrivateClientPacket(const uint8_t* b, unsigned len, uint32_t local, bool outgoing) {
    if (!ClientPacketShape(b, len)) return false;
    return outgoing
        ? ClientWord(b + 12) == local && PrivateClientEndpoint(ClientWord(b + 16), ClientPort(b + 22))
        : ClientWord(b + 16) == local && PrivateClientEndpoint(ClientWord(b + 12), ClientPort(b + 20));
}
}
