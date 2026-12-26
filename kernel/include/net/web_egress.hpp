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
// Portcheck keeps private diagnostics on link. Public unicast may use
// the configured IPv4 route, without widening the separate web policy.
constexpr bool PortcheckPrivate(uint32_t ip) {
    return (ip & 0xff000000u) == 0x0a000000u ||
           (ip & 0xfff00000u) == 0xac100000u ||
           (ip & 0xffff0000u) == 0xc0a80000u;
}
constexpr bool PortcheckEndpoint(uint32_t ip, uint32_t port, uint32_t local, uint32_t mask, uint32_t gateway) {
    if (!port || port > 65535 || !WebRoute(ip, local, mask, gateway)) return false;
    if (PortcheckPrivate(ip)) return PortcheckPrivate(local) && WebLocalHost(ip, local, mask);
    // Not a general private-network scanner, local loopback or shared CGNAT.
    // The verified foreground diagnostic executable still permits only one
    // target, a bounded list of TCP ports, and read/cancel (never write).
    return (ip & 0xffc00000u) != 0x64400000u;
}
// WHOIS for ipinfo (RFC 3912, #444): port 43 of a public address, reached
// through the gateway. Only the kernel's ipinfo launcher opens these
// connections (tcp_ipv4::WhoisExchange): no program is granted this policy.
constexpr bool WhoisPublic(uint32_t ip) {
    return WebUnicast(ip) && !PortcheckPrivate(ip) &&
           (ip & 0xffc00000u) != 0x64400000u;          // nor carrier-grade NAT
}
constexpr bool WhoisEndpoint(uint32_t ip, uint32_t port, uint32_t local, uint32_t mask, uint32_t gateway) {
    return port == 43 && gateway && WhoisPublic(ip) && (ip & mask) != (local & mask) &&
           WebRoute(ip, local, mask, gateway);
}
constexpr bool WhoisPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                           uint32_t gateway, bool outgoing) {
    if (!ClientPacketShape(b, len)) return false;
    return ClientPort(b + (outgoing ? 20 : 22)) >= 49152 &&
        ClientWord(b + (outgoing ? 12 : 16)) == local &&
        WhoisEndpoint(ClientWord(b + (outgoing ? 16 : 12)),
            ClientPort(b + (outgoing ? 22 : 20)), local, mask, gateway);
}
// KOs Browser (#171): ports 80 and 443 of a public address, through the
// gateway: never the local network, private, loopback or reserved ranges,
// so a page cannot reach the LAN. DNS answers are checked here as well,
// when the browser connects (no rebinding to a private address).
// The #172 lab build only (KOS_WEB_FETCH_LAB, never the normal image): two
// QEMU guestfwd fixtures on the local network, 10.0.2.100 and 10.0.2.101
// port 80, stand in for two web origins (tools/browser_fetch_test.py).
#ifdef KOS_WEB_FETCH_LAB
constexpr bool BrowserFixture(uint32_t ip, uint32_t port, uint32_t local, uint32_t mask) {
    return port == 80 && (ip == 0x0a000264u || ip == 0x0a000265u) && ip != local &&
           (ip & mask) == (local & mask);
}
#else
constexpr bool BrowserFixture(uint32_t, uint32_t, uint32_t, uint32_t) { return false; }
#endif
constexpr bool BrowserEndpoint(uint32_t ip, uint32_t port, uint32_t local, uint32_t mask, uint32_t gateway) {
    return ((port == 80 || port == 443) && gateway && WhoisPublic(ip) && (ip & mask) != (local & mask) &&
            WebRoute(ip, local, mask, gateway)) || BrowserFixture(ip, port, local, mask);
}
constexpr bool BrowserPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                             uint32_t gateway, bool outgoing) {
    if (!ClientPacketShape(b, len)) return false;
    return ClientPort(b + (outgoing ? 20 : 22)) >= 49152 &&
        ClientWord(b + (outgoing ? 12 : 16)) == local &&
        BrowserEndpoint(ClientWord(b + (outgoing ? 16 : 12)),
            ClientPort(b + (outgoing ? 22 : 20)), local, mask, gateway);
}
// RDAP for ipinfo (#444): port 443 of a public address, reached through the
// gateway. The ipinfo applet may connect only to the servers its launcher
// chose (UserProcessContext::ipinfo_servers); this is the link-level part.
constexpr bool RdapEndpoint(uint32_t ip, uint32_t port, uint32_t local, uint32_t mask, uint32_t gateway) {
    return port == 443 && gateway && WhoisPublic(ip) && (ip & mask) != (local & mask) &&
           WebRoute(ip, local, mask, gateway);
}
constexpr bool RdapPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                          uint32_t gateway, bool outgoing) {
    if (!ClientPacketShape(b, len)) return false;
    return ClientPort(b + (outgoing ? 20 : 22)) >= 49152 &&
        ClientWord(b + (outgoing ? 12 : 16)) == local &&
        RdapEndpoint(ClientWord(b + (outgoing ? 16 : 12)),
            ClientPort(b + (outgoing ? 22 : 20)), local, mask, gateway);
}
constexpr bool PortcheckPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                              uint32_t gateway, bool outgoing) {
    if (!ClientPacketShape(b, len)) return false;
    return ClientPort(b + (outgoing ? 20 : 22)) >= 49152 &&
        ClientWord(b + (outgoing ? 12 : 16)) == local &&
        PortcheckEndpoint(ClientWord(b + (outgoing ? 16 : 12)),
            ClientPort(b + (outgoing ? 22 : 20)), local, mask, gateway);
}
}
