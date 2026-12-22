#pragma once
#include <net/private_tcp_client.hpp>

namespace kos::net {
// Only ordinary IPv4 unicast. The root grant is a network capability,
// not a guarantee of peer identity or an HTTP/TLS security policy.
constexpr bool WebUnicast(uint32_t ip) {
    return (ip >> 24) != 0 && (ip >> 24) != 127 && (ip >> 28) < 14 &&
           (ip & 0xffff0000u) != 0xa9fe0000u;
}
constexpr bool WebLocalHost(uint32_t ip, uint32_t local, uint32_t mask) {
    const auto host = ~mask;
    return (ip & mask) == (local & mask) &&
        (host <= 1 || ((ip & host) != 0 && (ip & host) != host));
}
constexpr bool WebLink(uint32_t local, uint32_t mask, uint32_t gateway) {
    const auto host = ~mask;
    return mask && (host & (host + 1u)) == 0 && WebUnicast(local) &&
        WebLocalHost(local, local, mask) &&
        (!gateway || (gateway != local && WebUnicast(gateway) &&
                       WebLocalHost(gateway, local, mask)));
}
constexpr bool WebRoute(uint32_t ip, uint32_t local, uint32_t mask, uint32_t gateway) {
    if (!WebLink(local, mask, gateway) || !WebUnicast(ip) || ip == local) return false;
    if ((ip & mask) == (local & mask)) return WebLocalHost(ip, local, mask);
    return gateway != 0;
}
constexpr bool WebEndpoint(uint32_t ip, uint32_t port, uint32_t local, uint32_t mask, uint32_t gateway) {
    return (port == 80 || port == 443) && WebRoute(ip, local, mask, gateway);
}
constexpr bool WebPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                         uint32_t gateway, bool outgoing) {
    if (!ClientPacketShape(b, len)) return false;
    const auto local_port = ClientPort(b + (outgoing ? 20 : 22));
    return local_port >= 49152 &&
        ClientWord(b + (outgoing ? 12 : 16)) == local &&
        WebEndpoint(ClientWord(b + (outgoing ? 16 : 12)),
                    ClientPort(b + (outgoing ? 22 : 20)), local, mask, gateway);
}
}
