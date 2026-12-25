#pragma once

// Minimal in-kernel IPv4 stack: Ethernet + ARP + IPv4 + ICMP + UDP + DNS client.
//
// Frames come from the NIC driver (kos_nic_driver_rx) and are handled right
// away; replies the stack must give (ARP replies, ICMP echo replies) are sent
// from that same path. Blocking calls (Ping, Resolve) poll the NIC themselves
// so they do not depend on the 100 Hz timer for latency.
//
// IPv4 addresses are host-order integers: a.b.c.d == (a<<24)|(b<<16)|(c<<8)|d.

#include <lib/libc/net.h>

namespace kos {
namespace net {
namespace stack {

// Configure the interface and hook the NIC receive path. Safe to call again.
void Init(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns);
bool ChangeLinkMac(const uint8_t mac[6], bool unconfigure_ip);
void AnnounceAddress();
void InvalidateNeighbors();

// True once Init ran and a NIC can transmit.
bool IsReady();

// Read-only diagnostic snapshot. Call on CPU0, where config and NIC are owned.
// No polling, network I/O, or driver pointers.
struct LocalInfo {
    uint32_t ip, mask, gateway, dns;
    uint8_t mac[6];
    bool adapter;
};
LocalInfo ReadLocalInfo();

// Drain the NIC receive ring (safe from any thread).
void Poll();

// Monotonic clock (TSC calibrated against the PIT).
uint64_t NowUs();

// Calibrate the clock now if nobody has yet (needs no interrupts): for code
// that measures time before the network starts, such as drivers.
void EnsureClock();

// One ICMP echo probe. See kos_net_ping in lib/libc/net.h.
int32_t Ping(uint32_t dst, uint16_t ident, uint16_t seq, uint8_t ttl,
             uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);

// Nonblocking Ring 3 echo transaction, CPU0 only. Owner is a kernel task ID.
// A pending poll returns KOS_SC_E_AGAIN; a completed poll returns a snapshot.
int32_t StartUserPing(uint32_t owner, uint32_t dst, uint8_t ttl, uint32_t tick, bool udp = false);
int32_t PollUserPing(uint32_t owner, uint32_t tick, kos_ping_result_t& out);
void CancelUserPing(uint32_t owner);

// One UDP probe (classic traceroute). See kos_net_probe_udp in lib/libc/net.h.
int32_t ProbeUdp(uint32_t dst, uint16_t sport, uint16_t dport, uint8_t ttl,
                 uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);

// DNS A lookup through the configured server (dotted quads parse directly).
bool Resolve(const char* name, uint32_t* ip_out, uint32_t timeout_ms);

#ifdef KOS_RING3_DNS_TEST
int32_t StartUserDns(uint32_t owner, const char* name, uint32_t bytes, uint32_t timeout_ms);
int32_t PollUserDns(uint32_t owner, uint32_t handle, uint32_t& address);
int32_t CloseUserDns(uint32_t owner, uint32_t handle);
void CancelUserDns(uint32_t owner);
#endif

// Any question to the configured server: the whole response (whatever its
// rcode) is copied to out. Returns its length, 0 when nothing answered; *id
// is the question's id. Responses over 512 bytes are not taken (no EDNS).
uint32_t QueryDns(const char* name, uint16_t qtype, uint16_t* id, uint8_t* out, uint32_t cap, uint32_t timeout_ms);

// TXT records of name, one per line (out is NUL-terminated).
bool ResolveTxt(const char* name, char* out, uint32_t out_size, uint32_t timeout_ms);

// TXT records of name asked directly to server (e.g. an authoritative one).
bool ResolveTxtVia(uint32_t server, const char* name, char* out, uint32_t out_size,
                   uint32_t timeout_ms);

// Address configuration obtained from a DHCP server.
struct DhcpLease {
    uint32_t ip, mask, gateway, dns, server, lease_s;
};

// Run DISCOVER / OFFER / REQUEST / ACK on the NIC. Call after Init(0, 0, 0, 0)
// (the stack then accepts frames for any address), then Init again with the
// lease. The lease is not renewed.
bool Dhcp(DhcpLease* out, uint32_t timeout_ms);
// Release a current DHCP lease with its original MAC and IP. No ACK is expected.
// True means the RELEASE was transmitted, not that the server honored it.
bool ReleaseDhcp(const DhcpLease& lease);

// This network's public IPv4 address (the NAT's outside address): asks
// Google's authoritative servers for o-o.myaddr.l.google.com TXT, which
// answer with the address the query came from.
bool PublicAddress(uint32_t* ip_out);

// Name of an autonomous system ("TELEFONICA DE ESPANA S.A.U.") from Team
// Cymru (AS<n>.asn.cymru.com TXT).
bool AsName(uint32_t asn, char* out, uint32_t out_size);

// Country / AS of a public address via Team Cymru's DNS service
// (<d.c.b.a>.origin.asn.cymru.com TXT). ip 0 = this machine; private ranges
// are placed at this machine's location.
// Results are cached. See kos_net_geo in lib/libc/net.h.
void GeoLookupHop(uint32_t ip, kos_geo_t& out);
int32_t GeoLookup(uint32_t ip, kos_geo_t* out);

// Parse "a.b.c.d"; returns false if the text is not a dotted quad.
bool ParseIp(const char* s, uint32_t* ip_out);

// Format an address as "a.b.c.d" (out needs 16 bytes).
void FormatIp(uint32_t ip, char* out);

} // namespace stack
} // namespace net
} // namespace kos
