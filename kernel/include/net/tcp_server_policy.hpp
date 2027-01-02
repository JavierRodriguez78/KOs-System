#pragma once
#include <net/web_egress.hpp>
#include <kos/user_syscall.h>

// Authorized TCP listening in the normal image (#615): the policy of the web
// server role (UserProcessContext::TcpWebServer). Pure functions, so the
// host test (tools/tests/tcp_server_policy_test.cpp) checks the same code
// the kernel runs. The syscall side calls AuthorizeListen with the caller's
// UID; the TCP worker checks the address again against the live interface
// and filters every packet with ServerPacket.
namespace kos::net::tcp_server {

inline constexpr uint32_t LoopbackAddress = 0x7f000001u;
inline constexpr uint32_t AnyAddress = 0;
// Accepted connections waiting for ACCEPT, and their lifetime. As many as
// the stream slots (#618): lwIP completes every handshake of a worker round
// before the server can take any, so a burst of clients arriving together
// must fit here or the last ones are reset
inline constexpr unsigned Backlog = 4;
inline constexpr uint32_t BacklogTimeoutMs = 3000;
// Stream slots of the server's own mailbox: accepted and loopback client
// streams together, separate from the browser's and Portcheck's
inline constexpr unsigned StreamSlots = 4;

enum class Scope : uint8_t { Loopback, Lan, All };

// Ports below 1024 are only the web ports, and only for root. Every other
// port from 1024 up is open to the role.
constexpr bool PortAllowed(uint32_t port, uint32_t uid) {
    if (!port || port > 65535u) return false;
    if (port >= 1024u) return true;
    return uid == 0 && (port == 80u || port == 443u);
}

// Where a listen request may bind: 127.0.0.1 for any user with the role;
// the interface's current address (LAN) or 0.0.0.0 (every interface) only
// for root. Returns KOS_SC_OK and the scope, or a KOS_SC_E_* error.
constexpr int32_t AuthorizeListen(uint32_t address, uint32_t port, uint32_t uid,
                                  uint32_t link_ip, Scope& scope) {
    if (!port || port > 65535u) return KOS_SC_E_ARGUMENT;
    if (uid == 0xffffffffu) return KOS_SC_E_ACCESS;
    if (address == LoopbackAddress) scope = Scope::Loopback;
    else if (address == AnyAddress) scope = Scope::All;
    else if (link_ip && address == link_ip) scope = Scope::Lan;
    else if (!link_ip && (address >> 24) != 127u) return KOS_SC_E_UNAVAILABLE;
    else return KOS_SC_E_ACCESS;
    if (scope != Scope::Loopback && uid != 0) return KOS_SC_E_ACCESS;
    if (!PortAllowed(port, uid)) return KOS_SC_E_ACCESS;
    return KOS_SC_OK;
}

// Remote peers a listener answers. Loopback peers reach only a listener on
// 127.0.0.1 or 0.0.0.0 (lwIP's loop interface). From the network, only
// hosts of the interface's own subnet (the gateway included: a hypervisor
// forward or a LAN client), never routed Internet addresses, broadcast or
// the network address.
constexpr bool PeerAllowed(Scope scope, uint32_t remote, uint32_t local, uint32_t mask) {
    if ((remote >> 24) == 127u) return scope != Scope::Lan;
    if (scope == Scope::Loopback || !local || !mask) return false;
    return WebUnicast(remote) && remote != local && WebLocalHost(remote, local, mask);
}

// A loopback client stream of the role: only to its own live listener, on
// 127.0.0.1 and its exact port (a health check of the server it runs).
constexpr bool ConnectAllowed(uint32_t address, uint32_t port, bool live, Scope scope,
                              uint16_t listener_port) {
    return live && scope != Scope::Lan && address == LoopbackAddress &&
           port && port == listener_port;
}

// A packet of a server connection on the physical interface (the loop
// interface never reaches this filter). Inbound: from a subnet peer to the
// listener's port on our address; outbound: the reverse. `port` is the
// last LAN/all listener's port, kept after close while its streams finish;
// zero when no LAN/all listener ever opened.
constexpr bool ServerPacket(const uint8_t* b, unsigned len, uint32_t local, uint32_t mask,
                            uint16_t port, bool outgoing) {
    if (!port || !local || !ClientPacketShape(b, len)) return false;
    const auto ours = ClientWord(b + (outgoing ? 12 : 16));
    const auto theirs = ClientWord(b + (outgoing ? 16 : 12));
    const auto our_port = ClientPort(b + (outgoing ? 20 : 22));
    return ours == local && our_port == port && ClientPort(b + (outgoing ? 22 : 20)) != 0 &&
           PeerAllowed(Scope::Lan, theirs, local, mask);
}

// A connection request (SYN without ACK), which needs a live listener
constexpr bool OpeningSegment(const uint8_t* b, unsigned len) {
    return len >= 40 && (b[33] & 0x12u) == 0x02u;
}

}
