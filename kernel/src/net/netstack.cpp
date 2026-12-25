// Minimal in-kernel IPv4 stack: Ethernet, ARP, IPv4, ICMP, UDP and a DNS client.
// See include/net/netstack.hpp for the model. All multi-byte header fields are
// written and read byte by byte in network order, so host endianness never
// leaks onto the wire.

#include <net/netstack.hpp>
#ifdef KOS_USER_NET_WEB
#include <net/web_egress.hpp>
#endif
#ifdef KOS_RING3_DNS_TEST
#include <net/dns_a.hpp>
#include <net/dns_wire_identity.hpp>
#ifdef KOS_RING3_DNS_SEEDED_TEST
#include <kernel/seed_entropy.hpp>
#endif
#endif
#include <kos/user_syscall.h>
#include <net/nic.hpp>
#include <net/tcp_ipv4.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <drivers/net/e1000/e1000_poll.h>
#include <console/logger.hpp>
#include <lib/stdio.hpp>
#include <process/scheduler.hpp>

using kos::console::Logger;

namespace kos {
namespace net {
namespace stack {

namespace {

// ---------------------------------------------------------------- constants

constexpr uint16_t ETH_TYPE_IPV4 = 0x0800;
constexpr uint16_t ETH_TYPE_ARP  = 0x0806;
constexpr uint32_t ETH_HDR       = 14;
constexpr uint32_t ETH_MTU       = 1500;
constexpr uint32_t IP_HDR        = 20;
constexpr uint32_t UDP_HDR       = 8;
constexpr uint8_t  PROTO_ICMP    = 1;
constexpr uint8_t  PROTO_UDP     = 17;

constexpr uint8_t ICMP_ECHO_REPLY    = 0;
constexpr uint8_t ICMP_UNREACHABLE   = 3;
constexpr uint8_t ICMP_ECHO_REQUEST  = 8;
constexpr uint8_t ICMP_TIME_EXCEEDED = 11;

constexpr int ARP_CACHE_SIZE = 16;
constexpr int MAX_PROBES     = 4;

// ---------------------------------------------------------------- helpers

inline uint16_t rd16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline uint32_t rd32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
inline void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
inline void wr32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
inline void copy(uint8_t* d, const uint8_t* s, uint32_t n) { for (uint32_t i = 0; i < n; ++i) d[i] = s[i]; }

// RFC 1071 internet checksum, result ready to store with wr16.
uint16_t checksum(const uint8_t* p, uint32_t len) {
    uint32_t sum = 0;
    while (len > 1) { sum += rd16(p); p += 2; len -= 2; }
    if (len) sum += (uint32_t)p[0] << 8;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

// Single-CPU mutual exclusion: interrupts off while touching the NIC or the
// shared tables, restored to the caller's state afterwards.
struct IrqGuard {
    uint32_t flags;
    IrqGuard() { asm volatile("pushf; pop %0; cli" : "=r"(flags) :: "memory"); }
    ~IrqGuard() { if (flags & 0x200) asm volatile("sti" ::: "memory"); }
};

inline uint8_t inb(uint16_t port) { uint8_t v; asm volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }
inline void outb(uint16_t port, uint8_t v) { asm volatile("outb %0, %1" :: "a"(v), "Nd"(port)); }
inline uint64_t rdtsc() { uint32_t lo, hi; asm volatile("rdtsc" : "=a"(lo), "=d"(hi)); return ((uint64_t)hi << 32) | lo; }

// ---------------------------------------------------------------- state

struct Config {
    uint32_t ip, mask, gw, dns;
    uint8_t mac[6];
} g_cfg;
bool g_ready = false;
#ifdef KOS_TCP_LWIP
// Lock order: IPv4 config -> ARP for table access, or TX for sends.
// ARP table access releases its lock before sending. TCP input takes the queue lock
// after releasing this lock; the TCP thread never holds the queue during lwIP.
kos::arch::x86::smp::SpinLock tcp_link_lock{};
struct TcpLinkGuard {
    uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(tcp_link_lock);
    ~TcpLinkGuard() { kos::arch::x86::smp::SpinUnlockIrqRestore(tcp_link_lock, flags); }
};
uint32_t tcp_generation = 0;
#endif

struct ArpEntry { uint32_t ip; uint8_t mac[6]; bool used; };
ArpEntry g_arp[ARP_CACHE_SIZE];
int g_arp_next = 0;
kos::arch::x86::smp::SpinLock arp_lock{};
struct ArpGuard {
    uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(arp_lock);
    ~ArpGuard() { kos::arch::x86::smp::SpinUnlockIrqRestore(arp_lock, flags); }
};

// An ICMP echo (a = ident, b = seq) or UDP (a = source port, b = destination
// port) probe waiting for its answer.
struct Probe {
    volatile bool active;
    volatile bool done;
    uint8_t proto;
    uint32_t dst;
    uint16_t ident, seq;
    kos_ping_result_t result;
    uint64_t t_recv_us;
};
Probe g_probes[MAX_PROBES];

// The DNS query in flight (one at a time).
struct DnsWait {
    volatile bool active;
    volatile bool done;
    uint32_t server;
    uint16_t port, id;
    uint8_t buf[512];
    uint32_t len;
} g_dns;

#ifdef KOS_RING3_DNS_TEST
#ifndef KOS_USER_NET_WEB
constexpr uint32_t user_dns_server = 0x0A000202u; // QEMU socket fixture only.
#endif
struct UserDns {
    uint32_t owner, handle, local, server;
#ifdef KOS_USER_NET_WEB
    uint32_t generation;
#endif
    uint16_t port, id;
    dns_a::Name name;
    uint64_t deadline, next_send;
    int32_t result;
    uint32_t address;
    bool sent;
    uint8_t attempts, alias_hops;
};
UserDns user_dns[4];
uint32_t user_dns_handle_serial;
#ifdef KOS_USER_NET_WEB
dns_wire::TimedPool user_dns_wire;
#elif defined(KOS_RING3_DNS_SEEDED_TEST)
dns_wire::Pool user_dns_wire;
#else
uint32_t user_dns_serial;
#endif
kos::arch::x86::smp::SpinLock user_dns_lock{};
struct UserDnsGuard {
    uint32_t flags = kos::arch::x86::smp::SpinLockIrqSave(user_dns_lock);
    ~UserDnsGuard() { kos::arch::x86::smp::SpinUnlockIrqRestore(user_dns_lock, flags); }
};

bool user_dns_allowed(const dns_a::Name& name) {
#ifdef KOS_USER_NET_WEB
    // Normalize/Parse already validate every label and bounded name.
    return name.text[0] != 0;
#else
    constexpr dns_a::Name local_names[]{{"route.test"}, {"missing.test"}, {"slow.test"},
                                        {"alias.test"}, {"target.test"}, {"blocked.test"},
                                        {"truncated.test"}
#ifdef KOS_USER_NET_PRIVATE
                                        , {"tcp.test"}
#endif
                                        };
    for (const auto& fixture_name : local_names)
        if (dns_a::Same(name, fixture_name)) return true;
    return false;
#endif
}

// Use a fresh wire tuple for each new question, without changing its user handle.
int32_t user_dns_new_question(UserDns& s, const dns_a::Name& name) {
#ifdef KOS_RING3_DNS_SEEDED_TEST
    dns_wire::Identity wire{};
#ifdef KOS_USER_NET_WEB
    const auto now = NowUs();
    const auto result = user_dns_wire.Allocate(kos::kernel::entropy::ReadSeed, now, wire);
#else
    const auto result = user_dns_wire.Allocate(kos::kernel::entropy::ReadSeed, wire);
#endif
    if (result != KOS_SC_OK) return result;
#ifdef KOS_USER_NET_WEB
    // A successful CNAME follow-up retires its previous wire identity.
    if (s.port) user_dns_wire.Retire(s.port, now);
#endif
    s.id = wire.id;
    s.port = wire.port;
#else
    if (user_dns_serial >= dns_wire::PortCount) return KOS_SC_E_CAPACITY;
    s.id = static_cast<uint16_t>(++user_dns_serial);
    s.port = static_cast<uint16_t>(dns_wire::FirstPort - 1u + s.id);
#endif
    s.name = name;
    s.attempts = 0;
    s.sent = false;
    s.next_send = 0;
    return KOS_SC_OK;
}

void on_user_dns(const uint8_t* ip, uint16_t sport, uint16_t dport,
                 const uint8_t* payload, uint32_t len) {
    if (sport != 53 || dport < dns_wire::FirstPort || dport >= dns_wire::FirstPort + dns_wire::PortCount) return;
#ifdef KOS_USER_NET_WEB
    // Lock order: current IPv4 config, then DNS slot; never reversed.
    TcpLinkGuard link_guard;
#endif
    UserDnsGuard guard;
    for (auto& s : user_dns) {
        if (!s.owner || !s.sent || s.port != dport || s.result != KOS_SC_E_AGAIN ||
            s.local != rd32(ip + 16) || s.server != rd32(ip + 12) ||
            NowUs() >= s.deadline) continue;
#ifdef KOS_USER_NET_WEB
        if (s.generation != tcp_generation) continue;
#endif
        dns_a::Alias follow{};
        switch (dns_a::Parse(payload, len, s.id, s.name, s.address, follow,
                             dns_a::MaxAliasHops - s.alias_hops)) {
            case dns_a::Result::Ignore: break;
            case dns_a::Result::Address: s.result = KOS_SC_OK; break;
            case dns_a::Result::FollowAlias: {
                // Re-check the active profile before following an alias.
                if (!user_dns_allowed(follow.name)) s.result = KOS_SC_E_ACCESS;
                else {
                    const auto next = user_dns_new_question(s, follow.name);
                    if (next != KOS_SC_OK) s.result = next;
                    else s.alias_hops += follow.hops;
                }
                break;
            }
            case dns_a::Result::NxDomain:
            case dns_a::Result::NoAddress: s.result = KOS_SC_E_NOT_FOUND; break;
            case dns_a::Result::Truncated: s.result = KOS_SC_E_TOO_LONG; break;
            default: s.result = KOS_SC_E_IO; break;
        }
    }
}
#endif

// DHCP exchange in progress (one at a time, from Dhcp()).
struct DhcpWait {
    volatile bool active;
    volatile bool done;
    uint32_t xid;
    uint8_t buf[576];
    uint32_t len;
} g_dhcp;

uint16_t g_ip_id = 1;

// TSC clock
uint64_t g_tsc_per_us = 0;
uint64_t g_tsc_base = 0;

// ---------------------------------------------------------------- clock

// Count TSC cycles across a 50 ms one-shot of PIT channel 2. Needs no
// interrupts, so it works before multitasking starts.
void calibrate_clock() {
    const uint16_t PIT_50MS = 59659; // 1193182 Hz * 0.05 s
    IrqGuard g;
    uint8_t gate = inb(0x61);
    outb(0x61, (uint8_t)((gate & ~0x02) | 0x01)); // speaker off, gate on
    outb(0x43, 0xB0);                             // ch2, lo/hi byte, mode 0
    outb(0x42, (uint8_t)(PIT_50MS & 0xFF));
    outb(0x42, (uint8_t)(PIT_50MS >> 8));
    uint64_t t0 = rdtsc();
    uint32_t spins = 0;
    while (!(inb(0x61) & 0x20)) {
        if (++spins > 50000000u) break; // PIT absent: fall back below
    }
    uint64_t t1 = rdtsc();
    outb(0x61, gate);

    uint64_t per_us = (t1 - t0) / 50000u;
    if (spins > 50000000u || per_us == 0) per_us = 1000; // assume 1 GHz
    g_tsc_per_us = per_us;
    g_tsc_base = rdtsc();
}

// ---------------------------------------------------------------- link layer

bool send_frame(const uint8_t dst_mac[6], uint16_t type, uint8_t* frame, uint32_t payload_len) {
    IrqGuard g;
    copy(frame, dst_mac, 6);
    copy(frame + 6, g_cfg.mac, 6);
    wr16(frame + 12, type);
    uint32_t len = ETH_HDR + payload_len;
    if (len < 60) { for (uint32_t i = len; i < 60; ++i) frame[i] = 0; len = 60; }
    return kos_nic_send_frame(frame, len);
}

bool arp_lookup(uint32_t ip, uint8_t mac_out[6]) {
    ArpGuard g;
    for (int i = 0; i < ARP_CACHE_SIZE; ++i) {
        if (g_arp[i].used && g_arp[i].ip == ip) { copy(mac_out, g_arp[i].mac, 6); return true; }
    }
    return false;
}

void arp_store(uint32_t ip, const uint8_t mac[6]) {
    ArpGuard g;
    for (int i = 0; i < ARP_CACHE_SIZE; ++i) {
        if (g_arp[i].used && g_arp[i].ip == ip) { copy(g_arp[i].mac, mac, 6); return; }
    }
    ArpEntry& e = g_arp[g_arp_next];
    g_arp_next = (g_arp_next + 1) % ARP_CACHE_SIZE;
    e.ip = ip; copy(e.mac, mac, 6); e.used = true;
}

void arp_send(uint16_t op, const uint8_t dst_mac[6], const uint8_t target_mac[6], uint32_t target_ip) {
    IrqGuard g;
    uint8_t frame[64];
    uint8_t* a = frame + ETH_HDR;
    wr16(a + 0, 1);              // hardware: Ethernet
    wr16(a + 2, ETH_TYPE_IPV4);  // protocol: IPv4
    a[4] = 6; a[5] = 4;
    wr16(a + 6, op);
    copy(a + 8, g_cfg.mac, 6);
    wr32(a + 14, g_cfg.ip);
    copy(a + 18, target_mac, 6);
    wr32(a + 24, target_ip);
    send_frame(dst_mac, ETH_TYPE_ARP, frame, 28);
}

const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
const uint8_t ZERO_MAC[6]  = {0, 0, 0, 0, 0, 0};

// Next hop for dst: itself on the local subnet, else the gateway.
uint32_t next_hop(uint32_t dst) {
    if ((dst & g_cfg.mask) == (g_cfg.ip & g_cfg.mask)) return dst;
    return g_cfg.gw;
}

bool arp_resolve(uint32_t ip, uint8_t mac_out[6], uint32_t timeout_ms) {
    if (ip == 0xFFFFFFFFu) { copy(mac_out, BROADCAST, 6); return true; }
    if (arp_lookup(ip, mac_out)) return true;
    const uint64_t start = NowUs();
    uint64_t last_req = 0;
    bool first = true;
    while (NowUs() - start < (uint64_t)timeout_ms * 1000u) {
        if (first || NowUs() - last_req > 250000u) { // re-ask every 250 ms
            arp_send(1, BROADCAST, ZERO_MAC, ip);
            last_req = NowUs();
            first = false;
        }
        Poll();
        if (arp_lookup(ip, mac_out)) return true;
    }
    return false;
}

// ---------------------------------------------------------------- IPv4

// frame must have room for ETH_HDR + IP_HDR + payload_len; the payload is
// already in place at frame + ETH_HDR + IP_HDR.
bool ip_send(const uint8_t dst_mac[6], uint32_t dst, uint8_t proto, uint8_t ttl,
             uint8_t* frame, uint32_t payload_len) {
    uint8_t* ip = frame + ETH_HDR;
    ip[0] = 0x45; ip[1] = 0;
    wr16(ip + 2, (uint16_t)(IP_HDR + payload_len));
    wr16(ip + 4, g_ip_id++);
    wr16(ip + 6, 0x4000);        // don't fragment
    ip[8] = ttl; ip[9] = proto;
    wr16(ip + 10, 0);
    wr32(ip + 12, g_cfg.ip);
    wr32(ip + 16, dst);
    wr16(ip + 10, checksum(ip, IP_HDR));
    return send_frame(dst_mac, ETH_TYPE_IPV4, frame, IP_HDR + payload_len);
}

// ---------------------------------------------------------------- receive path

Probe* find_probe(uint8_t proto, uint16_t ident, uint16_t seq) {
    for (int i = 0; i < MAX_PROBES; ++i) {
        Probe& p = g_probes[i];
        if (p.active && !p.done && p.proto == proto && p.ident == ident && p.seq == seq) return &p;
    }
    return nullptr;
}

void complete_probe(Probe* p, int32_t status, uint32_t from, uint8_t ttl,
                    uint8_t type, uint8_t code, uint32_t bytes) {
    p->t_recv_us = NowUs();
    p->result.status = status;
    p->result.from_ip = from;
    p->result.ttl = ttl;
    p->result.icmp_type = type;
    p->result.icmp_code = code;
    p->result.bytes = (uint16_t)bytes;
    p->done = true;
}

void on_icmp(const uint8_t* eth_src, const uint8_t* iph, const uint8_t* icmp, uint32_t len) {
    if (len < 8 || checksum(icmp, len) != 0) return;
    const uint32_t src = rd32(iph + 12);
    const uint8_t type = icmp[0];

    if (type == ICMP_ECHO_REQUEST) {
        // Answer pings aimed at us, straight back to the sender's MAC.
        if (len > ETH_MTU - IP_HDR) return;
        static uint8_t frame[ETH_HDR + ETH_MTU];
        uint8_t* out = frame + ETH_HDR + IP_HDR;
        copy(out, icmp, len);
        out[0] = ICMP_ECHO_REPLY;
        wr16(out + 2, 0);
        wr16(out + 2, checksum(out, len));
        ip_send(eth_src, src, PROTO_ICMP, 64, frame, len);
        return;
    }

    if (type == ICMP_ECHO_REPLY) {
        if (Probe* p = find_probe(PROTO_ICMP, rd16(icmp + 4), rd16(icmp + 6)))
            if (src == p->dst && icmp[1] == 0)
                complete_probe(p, KOS_PING_REPLY, src, iph[8], type, icmp[1], len);
        return;
    }

    if (type == ICMP_TIME_EXCEEDED || type == ICMP_UNREACHABLE) {
        // The error quotes our original IP header + its first 8 payload bytes.
        const uint8_t* inner = icmp + 8;
        if (len < 8 + IP_HDR + 8) return;
        const uint32_t ihl = (uint32_t)(inner[0] & 0x0F) * 4;
        if (ihl < IP_HDR || len < 8 + ihl + 8) return;
        const uint8_t* orig = inner + ihl;
        Probe* p = nullptr;
        if (inner[9] == PROTO_ICMP && orig[0] == ICMP_ECHO_REQUEST)
            p = find_probe(PROTO_ICMP, rd16(orig + 4), rd16(orig + 6));
        else if (inner[9] == PROTO_UDP)
            p = find_probe(PROTO_UDP, rd16(orig), rd16(orig + 2));
        if (!p || rd32(inner + 16) != p->dst || rd32(inner + 12) != g_cfg.ip) return;
        int32_t st = (type == ICMP_TIME_EXCEEDED) ? KOS_PING_TTL_EXCEEDED : KOS_PING_UNREACHABLE;
        // UDP probes arrive when the destination refuses the port (traceroute's
        // classic "port unreachable" end condition).
        if (p->proto == PROTO_UDP && type == ICMP_UNREACHABLE && icmp[1] == 3 && src == p->dst)
            st = KOS_PING_REPLY;
        complete_probe(p, st, src, iph[8], type, icmp[1], len);
    }
}

void on_udp(const uint8_t* iph, const uint8_t* udp, uint32_t len) {
    if (len < UDP_HDR) return;
    const uint16_t sport = rd16(udp), dport = rd16(udp + 2);
    uint32_t ulen = rd16(udp + 4);
    if (ulen < UDP_HDR || ulen > len) return;
    ulen -= UDP_HDR;
#ifdef KOS_RING3_DNS_TEST
    on_user_dns(iph, sport, dport, udp + UDP_HDR, ulen);
#endif
    if (g_dns.active && !g_dns.done && sport == 53 && dport == g_dns.port &&
        rd32(iph + 12) == g_dns.server && ulen <= sizeof(g_dns.buf)) {
        copy(g_dns.buf, udp + UDP_HDR, ulen);
        g_dns.len = ulen;
        g_dns.done = true;
    }
    if (g_dhcp.active && !g_dhcp.done && sport == 67 && dport == 68 &&
        ulen >= 240 && ulen <= sizeof(g_dhcp.buf) && rd32(udp + UDP_HDR + 4) == g_dhcp.xid) {
        const auto* b = udp + UDP_HDR;
        if (b[0] != 2 || b[1] != 1 || b[2] != 6 || rd32(b + 236) != 0x63825363u) return;
        for (int i = 0; i < 6; ++i) if (b[28 + i] != g_cfg.mac[i]) return;
        copy(g_dhcp.buf, b, ulen);
        g_dhcp.len = ulen;
        g_dhcp.done = true;
    }
}

void on_arp(const uint8_t* eth, const uint8_t* a, uint32_t len) {
    (void)eth;
    if (len < 28 || rd16(a) != 1 || rd16(a + 2) != ETH_TYPE_IPV4 || a[4] != 6 || a[5] != 4) return;
#ifdef KOS_TCP_LWIP
    TcpLinkGuard guard;
#endif
    const uint16_t op = rd16(a + 6);
    const uint32_t sip = rd32(a + 14), tip = rd32(a + 24);
    if (sip != 0 && (sip & g_cfg.mask) == (g_cfg.ip & g_cfg.mask)) arp_store(sip, a + 8);
    if (op == 1 && tip == g_cfg.ip) arp_send(2, a + 8, a + 8, sip);
}

void on_frame(const uint8_t* frame, uint32_t len) {
    if (!g_ready || len < ETH_HDR) return;
    const uint16_t type = rd16(frame + 12);
    const uint8_t* p = frame + ETH_HDR;
    const uint32_t plen = len - ETH_HDR;

    if (type == ETH_TYPE_ARP) { on_arp(frame, p, plen); return; }
    if (type != ETH_TYPE_IPV4 || plen < IP_HDR) return;

    const uint32_t ihl = (uint32_t)(p[0] & 0x0F) * 4;
    if ((p[0] >> 4) != 4 || ihl < IP_HDR || plen < ihl) return;
    uint32_t total = rd16(p + 2);
    if (total < ihl || total > plen) return;            // frames may carry padding
    if (checksum(p, ihl) != 0) return;
    if ((rd16(p + 6) & 0x3FFF) != 0) return;            // fragments: not supported
    const uint32_t dst = rd32(p + 16);

#ifdef KOS_TCP_LWIP
    if (p[9] == 6) {
        const auto link = tcp_ipv4::ReadLink();
        if (link.ip && dst == link.ip && ihl == IP_HDR && total >= IP_HDR + 20 && total <= ETH_MTU)
            tcp_ipv4::Enqueue(link.generation, p, static_cast<uint16_t>(total));
        return;
    }
#endif
    if (dst != g_cfg.ip && dst != 0xFFFFFFFFu && g_cfg.ip != 0) return;
    if (p[9] == PROTO_ICMP) on_icmp(frame + 6, p, p + ihl, total - ihl);
    else if (p[9] == PROTO_UDP) on_udp(p, p + ihl, total - ihl);
}

// ---------------------------------------------------------------- DNS

uint32_t dns_build_query(const char* name, uint16_t id, uint16_t qtype, uint8_t* out, uint32_t max) {
    if (max < 12 + 256 + 4) return 0;
    wr16(out + 0, id);
    wr16(out + 2, 0x0100);        // recursion desired
    wr16(out + 4, 1);             // one question
    wr16(out + 6, 0); wr16(out + 8, 0); wr16(out + 10, 0);
    uint32_t pos = 12;
    const char* label = name;
    for (const char* c = name;; ++c) {
        if (*c == '.' || *c == '\0') {
            uint32_t n = (uint32_t)(c - label);
            if (n == 0) { if (*c == '\0' && c != name) break; return 0; } // allow trailing dot
            if (n > 63 || pos + 1 + n + 5 > max) return 0;
            out[pos++] = (uint8_t)n;
            for (uint32_t i = 0; i < n; ++i) out[pos++] = (uint8_t)label[i];
            if (*c == '\0') break;
            label = c + 1;
        }
    }
    out[pos++] = 0;
    wr16(out + pos, qtype); pos += 2;
    wr16(out + pos, 1); pos += 2; // class IN
    return pos;
}

uint32_t dns_skip_name(const uint8_t* m, uint32_t len, uint32_t pos) {
    while (pos < len) {
        uint8_t n = m[pos];
        if (n == 0) return pos + 1;
        if ((n & 0xC0) == 0xC0) return pos + 2;
        pos += 1u + n;
    }
    return 0;
}

constexpr uint16_t DNS_TYPE_A = 1;
constexpr uint16_t DNS_TYPE_TXT = 16;

// Find the first answer of type qtype (class IN). CNAMEs come first and are
// skipped. Returns its rdata offset and length.
bool dns_find_answer(const uint8_t* m, uint32_t len, uint16_t id, uint16_t qtype,
                     uint32_t* rd_off, uint32_t* rd_len) {
    if (len < 12 || rd16(m) != id) return false;
    const uint16_t flags = rd16(m + 2);
    if (!(flags & 0x8000) || (flags & 0x000F) != 0) return false;
    const uint16_t qd = rd16(m + 4), an = rd16(m + 6);
    uint32_t pos = 12;
    for (uint16_t i = 0; i < qd; ++i) {
        pos = dns_skip_name(m, len, pos);
        if (pos == 0 || pos + 4 > len) return false;
        pos += 4;
    }
    for (uint16_t i = 0; i < an; ++i) {
        pos = dns_skip_name(m, len, pos);
        if (pos == 0 || pos + 10 > len) return false;
        const uint16_t type = rd16(m + pos), cls = rd16(m + pos + 2), rdlen = rd16(m + pos + 8);
        pos += 10;
        if (pos + rdlen > len) return false;
        if (type == qtype && cls == 1) { *rd_off = pos; *rd_len = rdlen; return true; }
        pos += rdlen;
    }
    return false;
}

bool str_ieq(const char* a, const char* b) {
    for (; *a && *b; ++a, ++b) {
        char x = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char y = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (x != y) return false;
    }
    return *a == *b;
}

} // namespace

#ifdef KOS_TCP_LWIP
static tcp_ipv4::Link tcp_read_link() {
    TcpLinkGuard guard;
    tcp_ipv4::Link link{g_cfg.ip, g_cfg.mask, g_cfg.gw, tcp_generation, {}};
    copy(link.mac, g_cfg.mac, 6);
    return link;
}

static tcp_ipv4::SendResult tcp_transmit(const tcp_ipv4::Link& link, uint32_t destination,
                                         const uint8_t* ip, uint16_t len, bool request_arp) {
    using R = tcp_ipv4::SendResult;
    TcpLinkGuard guard;
    if (link.generation != tcp_generation || !g_cfg.ip || (destination >> 24) == 127 ||
        !destination || destination == 0xFFFFFFFFu || (destination >> 28) >= 14 ||
        len < IP_HDR + 20 || len > ETH_MTU || ip[0] != 0x45 || ip[9] != 6 ||
        rd16(ip + 2) != len || rd32(ip + 12) != g_cfg.ip || rd32(ip + 16) != destination)
        return R::NoRoute;
    const auto host = ~g_cfg.mask;
    if (host > 1 && (destination & g_cfg.mask) == (g_cfg.ip & g_cfg.mask) &&
        (destination & host) == host) return R::NoRoute;
    const auto hop = next_hop(destination);
    if (!hop) return R::NoRoute;
    uint8_t mac[6];
    if (!arp_lookup(hop, mac)) {
        if (request_arp) arp_send(1, BROADCAST, ZERO_MAC, hop);
        return R::Retry; // lwIP owns the pending segment and its retry timer
    }
    uint8_t frame[ETH_HDR + ETH_MTU];
    auto* out = frame + ETH_HDR;
    copy(out, ip, len);
    wr16(out + 10, 0);
    wr16(out + 10, checksum(out, IP_HDR));
    return send_frame(mac, ETH_TYPE_IPV4, frame, len) ? R::Sent : R::Retry;
}
#endif

// ---------------------------------------------------------------- public API

void Init(uint32_t ip, uint32_t mask, uint32_t gateway, uint32_t dns) {
    if (g_tsc_per_us == 0) calibrate_clock();
    {
#ifdef KOS_TCP_LWIP
        TcpLinkGuard g;
        ++tcp_generation;
        InvalidateNeighbors();
#else
        IrqGuard g;
#endif
        g_cfg.ip = ip; g_cfg.mask = mask; g_cfg.gw = gateway; g_cfg.dns = dns;
        if (!kos_nic_get_mac(g_cfg.mac)) copy(g_cfg.mac, ZERO_MAC, 6);
        g_ip_id = (uint16_t)(rdtsc() & 0xFFFF);
        g_ready = true;
    }
    kos_nic_register_rx(on_frame);

    char a[16], b[16];
    FormatIp(ip, a);
    Logger::LogKV("netstack: up, ip", a);
    kos::sys::snprintf(b, sizeof(b), "%u", (uint32_t)g_tsc_per_us);
    Logger::LogKV("netstack: TSC MHz", b);

    // Learn the gateway's MAC now so the first ping does not pay for it.
    uint8_t mac[6];
    if (gateway) arp_resolve(gateway, mac, 200);
}

bool ChangeLinkMac(const uint8_t mac[6], bool unconfigure_ip) {
#ifdef KOS_TCP_LWIP
    TcpLinkGuard g;
#else
    IrqGuard g;
#endif
    if (g_dhcp.active || !kos_nic_apply_mac(mac)) return false;
#ifdef KOS_TCP_LWIP
    ++tcp_generation;
#endif
    copy(g_cfg.mac, mac, 6);
    InvalidateNeighbors();
    if (unconfigure_ip) g_cfg.ip = g_cfg.mask = g_cfg.gw = g_cfg.dns = 0;
    return true;
}

void InvalidateNeighbors() {
    ArpGuard guard;
    for (auto& entry : g_arp) entry.used = false;
    g_arp_next = 0;
}

void AnnounceAddress() {
    IrqGuard g;
    if (g_cfg.ip) arp_send(1, BROADCAST, ZERO_MAC, g_cfg.ip);
}

bool IsReady() { return g_ready; }

LocalInfo ReadLocalInfo() {
    IrqGuard guard;
    LocalInfo info{};
    info.adapter = kos_nic_get_mac(info.mac);
    if (info.adapter && g_ready) {
        info.ip = g_cfg.ip;
        info.mask = g_cfg.mask;
        info.gateway = g_cfg.gw;
        info.dns = g_cfg.dns;
    }
    return info;
}

void Poll() {
    IrqGuard g;
    e1000_rx_poll();
}

void EnsureClock() {
    if (g_tsc_per_us == 0) calibrate_clock();
}

uint64_t NowUs() {
    if (g_tsc_per_us == 0) return 0;
    return (rdtsc() - g_tsc_base) / g_tsc_per_us;
}

namespace {

int32_t probe(uint8_t proto, uint32_t dst, uint16_t a, uint16_t b, uint8_t ttl,
              uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out) {
    kos_ping_result_t local;
    kos_ping_result_t* r = out ? out : &local;
    for (uint32_t i = 0; i < sizeof(*r); ++i) ((uint8_t*)r)[i] = 0;
    r->status = KOS_PING_ERROR;
    if (!g_ready || dst == 0 || ttl == 0 || payload_len > ETH_MTU - IP_HDR - 8) return r->status;

    // Our own address answers locally, like any OS loopback.
    if (dst == g_cfg.ip || (dst >> 24) == 127) {
        r->status = KOS_PING_REPLY; r->from_ip = dst; r->ttl = 64;
        r->bytes = (uint16_t)(8 + payload_len); r->rtt_us = 1;
        return r->status;
    }

    uint8_t mac[6];
    if (!arp_resolve(next_hop(dst), mac, timeout_ms < 1000 ? timeout_ms : 1000)) {
        r->status = KOS_PING_UNREACHABLE; r->from_ip = g_cfg.ip;
        r->icmp_type = ICMP_UNREACHABLE; r->icmp_code = 1; // host unreachable
        return r->status;
    }

    Probe* p = nullptr;
    {
        IrqGuard g;
        for (int i = 0; i < MAX_PROBES; ++i) if (!g_probes[i].active) { p = &g_probes[i]; break; }
        if (!p) return r->status;
        p->proto = proto; p->dst = dst; p->ident = a; p->seq = b;
        p->done = false; p->active = true;
    }

    static uint8_t frame[ETH_HDR + ETH_MTU];
    uint8_t* hdr = frame + ETH_HDR + IP_HDR;
    const uint32_t len = 8u + payload_len;   // ICMP and UDP headers are both 8 bytes
    uint64_t t0;
    bool sent;
    {
        IrqGuard g; // frame is shared: build and send in one go
        for (uint32_t i = 0; i < payload_len; ++i) hdr[8 + i] = (uint8_t)(0x40 + i);
        if (proto == PROTO_ICMP) {
            hdr[0] = ICMP_ECHO_REQUEST; hdr[1] = 0;
            wr16(hdr + 2, 0);
            wr16(hdr + 4, a);
            wr16(hdr + 6, b);
            wr16(hdr + 2, checksum(hdr, len));
        } else {
            wr16(hdr + 0, a);
            wr16(hdr + 2, b);
            wr16(hdr + 4, (uint16_t)len);
            wr16(hdr + 6, 0);                // checksum optional over IPv4
        }
        t0 = NowUs();
        sent = ip_send(mac, dst, proto, ttl, frame, len);
    }

    if (sent) {
        const uint64_t limit = (uint64_t)timeout_ms * 1000u;
        while (!p->done && NowUs() - t0 < limit) {
            Poll();
            asm volatile("pause");
        }
    }

    {
        IrqGuard g;
        if (p->done) {
            *r = p->result;
            uint64_t rtt = p->t_recv_us - t0;
            r->rtt_us = rtt ? (uint32_t)rtt : 1;
        } else {
            r->status = sent ? KOS_PING_TIMEOUT : KOS_PING_ERROR;
        }
        p->active = false;
    }
    return r->status;
}

} // namespace

int32_t Ping(uint32_t dst, uint16_t ident, uint16_t seq, uint8_t ttl,
             uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out) {
    return probe(PROTO_ICMP, dst, ident, seq, ttl, payload_len, timeout_ms, out);
}

namespace {
struct UserPing {
    uint32_t owner, destination, hop;
    uint32_t started;
    uint8_t ttl;
    uint64_t sent_at;
    Probe* probe;
    bool complete, udp;
    kos_ping_result_t result;
} user_ping{};
uint32_t last_user_ping;
bool user_ping_cooldown;
uint16_t echo_ident;

void finish_user_ping(int32_t status) {
    if (user_ping.probe) {
        user_ping.probe->active = false;
        user_ping.probe = nullptr;
    }
    user_ping.result.status = status;
    user_ping.complete = true;
}

bool is_unicast(uint32_t ip) {
    const auto first = ip >> 24;
    if (first == 0 || first >= 224) return false;
    const auto host = ~g_cfg.mask;
    // A /31 point-to-point network has no directed broadcast.
    return !(host > 1 && (ip & g_cfg.mask) == (g_cfg.ip & g_cfg.mask) && (ip & host) == host);
}

void advance_user_ping(uint32_t tick) {
    const bool expired = tick - user_ping.started >= 100u;
    if (user_ping.complete) return;
    if (auto* p = user_ping.probe) {
        if (p->done) {
            user_ping.result = p->result;
            const uint64_t us = p->t_recv_us > user_ping.sent_at ? p->t_recv_us - user_ping.sent_at : 1;
            user_ping.result.rtt_us = us > 1000000u ? 1000000u : static_cast<uint32_t>(us);
            finish_user_ping(p->result.status);
        } else if (expired) {
            finish_user_ping(KOS_PING_TIMEOUT);
        }
        return;
    }
    uint8_t mac[6];
    if (!arp_lookup(user_ping.hop, mac)) {
        if (expired) finish_user_ping(KOS_PING_UNREACHABLE);
        return;
    }
    if (expired) { finish_user_ping(KOS_PING_TIMEOUT); return; }
    Probe* p = nullptr;
    for (auto& slot : g_probes) if (!slot.active) { p = &slot; break; }
    if (!p) { finish_user_ping(KOS_PING_ERROR); return; }
    // Reserve a private tuple. The user supplies neither ports nor data.
    const uint8_t proto = user_ping.udp ? PROTO_UDP : PROTO_ICMP;
    const uint16_t seq = user_ping.udp ? uint16_t(33433u + user_ping.ttl) : 1;
    uint16_t ident;
    do {
        ident = ++echo_ident;
        if (user_ping.udp) ident = uint16_t(49152u | (ident & 0x3FFFu));
    } while (find_probe(proto, ident, seq));
    *p = {};
    p->active = true;
    p->proto = proto;
    p->ident = ident;
    p->seq = seq;
    p->dst = user_ping.destination;
    user_ping.probe = p;

    uint8_t frame[ETH_HDR + IP_HDR + 64]{};
    auto* hdr = frame + ETH_HDR + IP_HDR;
    if (user_ping.udp) {
        wr16(hdr, ident);
        wr16(hdr + 2, seq);
        wr16(hdr + 4, 64);
    } else {
        hdr[0] = ICMP_ECHO_REQUEST;
        wr16(hdr + 4, ident);
        wr16(hdr + 6, seq);
        wr16(hdr + 2, checksum(hdr, 64));
    }
    user_ping.sent_at = NowUs();
    if (!ip_send(mac, p->dst, proto, user_ping.ttl, frame, 64)) finish_user_ping(KOS_PING_ERROR);
}
} // namespace

int32_t StartUserPing(uint32_t owner, uint32_t dst, uint8_t ttl, uint32_t tick, bool udp) {
    IrqGuard guard;
    if (!owner || !ttl || !is_unicast(dst)) return KOS_SC_E_ARGUMENT;
    if (user_ping.owner && tick - user_ping.started < 100u) return KOS_SC_E_AGAIN;
    if (user_ping.owner) {
        finish_user_ping(KOS_PING_TIMEOUT);
        user_ping = {};
    }
    if (user_ping_cooldown && tick - last_user_ping < 25u) return KOS_SC_E_AGAIN;
    uint8_t active_mac[6];
    const bool configured = g_ready && g_cfg.ip && kos_nic_get_mac(active_mac);
    const bool local = (dst >> 24) == 127 || (configured && dst == g_cfg.ip);
    if (!local && (!configured || !next_hop(dst))) return KOS_SC_E_UNAVAILABLE;
    user_ping_cooldown = true;
    last_user_ping = tick;
    user_ping.owner = owner;
    user_ping.destination = dst;
    user_ping.ttl = ttl;
    user_ping.udp = udp;
    user_ping.started = tick;
    if (local) {
        user_ping.result.from_ip = dst;
        user_ping.result.ttl = 64;
        user_ping.result.bytes = 64;
        user_ping.result.rtt_us = 1;
        finish_user_ping(KOS_PING_REPLY);
        return KOS_SC_OK;
    }
    user_ping.hop = next_hop(dst);
    uint8_t mac[6];
    if (!arp_lookup(user_ping.hop, mac)) arp_send(1, BROADCAST, ZERO_MAC, user_ping.hop);
    advance_user_ping(tick);
    return KOS_SC_OK;
}

int32_t PollUserPing(uint32_t owner, uint32_t tick, kos_ping_result_t& out) {
    IrqGuard guard;
    if (!owner || user_ping.owner != owner) return KOS_SC_E_NOT_FOUND;
    advance_user_ping(tick);
    if (!user_ping.complete) return KOS_SC_E_AGAIN;
    out = user_ping.result;
    user_ping = {};
    return KOS_SC_OK;
}

void CancelUserPing(uint32_t owner) {
    IrqGuard guard; // Called by the CPU0 reaper, without the scheduler lock.
    if (!owner || user_ping.owner != owner) return;
    finish_user_ping(KOS_PING_TIMEOUT);
    user_ping = {};
}

int32_t ProbeUdp(uint32_t dst, uint16_t sport, uint16_t dport, uint8_t ttl,
                 uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out) {
    return probe(PROTO_UDP, dst, sport, dport, ttl, payload_len, timeout_ms, out);
}

namespace {

// Send one DNS question and wait for the answer. On success the response is
// in g_dns.buf (the caller holds g_dns.active) and *id_out is its id.
bool dns_exchange(uint32_t server, const char* name, uint16_t qtype, uint32_t timeout_ms,
                  uint16_t* id_out) {
    static uint16_t counter = 0;
    uint8_t mac[6];
    if (!arp_resolve(next_hop(server), mac, 1000)) return false;
    static uint8_t frame[ETH_HDR + ETH_MTU];
    const int tries = 3;
    const uint32_t per_try_ms = timeout_ms / tries ? timeout_ms / tries : 1;
    for (int attempt = 0; attempt < tries; ++attempt) {
        const uint16_t id = (uint16_t)(rdtsc() ^ (++counter * 0x9E37u));
        const uint16_t port = (uint16_t)(49152u + ((id + counter) & 0x3FFF));
        uint8_t* udp = frame + ETH_HDR + IP_HDR;
        bool sent;
        {
            IrqGuard g;
            const uint32_t qlen = dns_build_query(name, id, qtype, udp + UDP_HDR, ETH_MTU - IP_HDR - UDP_HDR);
            if (qlen == 0) return false;
            g_dns.server = server; g_dns.port = port; g_dns.id = id; g_dns.done = false; g_dns.len = 0;
            wr16(udp + 0, port);
            wr16(udp + 2, 53);
            wr16(udp + 4, (uint16_t)(UDP_HDR + qlen));
            wr16(udp + 6, 0);       // checksum optional over IPv4
            sent = ip_send(mac, server, PROTO_UDP, 64, frame, UDP_HDR + qlen);
        }
        if (!sent) continue;
        const uint64_t t0 = NowUs();
        while (!g_dns.done && NowUs() - t0 < (uint64_t)per_try_ms * 1000u) {
            Poll();
            asm volatile("pause");
        }
        if (g_dns.done) { *id_out = id; return true; }
    }
    return false;
}

// Serialize DNS users: one query in flight at a time.
struct DnsLock {
    bool acquired = false;
    DnsLock() {
        const auto start = NowUs();
        // An interactive shell may have a higher priority than the network
        // worker (which performs public-IP/geo DNS). Polling indefinitely
        // can starve the worker holding this lease on a single CPU.
        for (uint32_t attempts = 0; attempts < 100000u; ++attempts) {
            { IrqGuard g; if (!g_dns.active) { g_dns.active = true; acquired = true; return; } }
            if (NowUs() - start >= 2500000ull) break;
            uint32_t flags;
            asm volatile("pushfl; popl %0" : "=r"(flags));
            if ((flags & 0x200u) && kos::process::g_scheduler &&
                kos::process::g_scheduler->IsSchedulingEnabled() &&
                kos::process::g_scheduler->GetCurrentTask()) {
                kos::process::SchedulerAPI::SleepThread(10);
            } else {
                Poll();
                asm volatile("pause");
            }
        }
    }
    ~DnsLock() { if (acquired) { IrqGuard g; g_dns.active = false; } }
    explicit operator bool() const { return acquired; }
};

} // namespace

#ifdef KOS_RING3_DNS_TEST
int32_t StartUserDns(uint32_t owner, const char* name, uint32_t bytes, uint32_t timeout_ms) {
    dns_a::Name q{};
    if (!owner || timeout_ms < 100 || timeout_ms > 5000 || !dns_a::Normalize(name, bytes, q))
        return KOS_SC_E_ARGUMENT;
    // Do not turn the fixture into an arbitrary DNS egress capability.
    if (!user_dns_allowed(q)) return KOS_SC_E_ACCESS;
#ifdef KOS_USER_NET_WEB
    TcpLinkGuard link_guard;
    if (!g_ready || !g_tsc_per_us || !WebRoute(g_cfg.dns, g_cfg.ip, g_cfg.mask, g_cfg.gw))
        return KOS_SC_E_UNAVAILABLE;
#else
    if (!g_ready || !g_cfg.ip || g_cfg.dns != user_dns_server || !g_tsc_per_us)
        return KOS_SC_E_UNAVAILABLE;
#endif
    UserDnsGuard guard;
    UserDns* slot = nullptr;
    unsigned owned = 0;
    for (auto& s : user_dns) {
        if (s.owner == owner) ++owned;
        if (!s.owner && !slot) slot = &s;
    }
    // Never reuse a handle or wire tuple during this fixture boot.
    if (!slot || owned >= 2 || user_dns_handle_serial == 0x7fffffffu)
        return KOS_SC_E_CAPACITY;
    const auto result = user_dns_new_question(*slot, q);
    if (result != KOS_SC_OK) return result;
    slot->owner = owner;
    slot->handle = ++user_dns_handle_serial;
    slot->local = g_cfg.ip;
    slot->server = g_cfg.dns;
#ifdef KOS_USER_NET_WEB
    slot->generation = tcp_generation;
#endif
    slot->deadline = NowUs() + uint64_t(timeout_ms) * 1000u;
    slot->result = KOS_SC_E_AGAIN;
    slot->alias_hops = 0;
    slot->address = 0;
    return static_cast<int32_t>(slot->handle);
}

int32_t PollUserDns(uint32_t owner, uint32_t handle, uint32_t& address) {
#ifdef KOS_USER_NET_WEB
    TcpLinkGuard link_guard;
#endif
    UserDnsGuard guard;
    for (auto& s : user_dns) {
        if (!s.owner || s.owner != owner || s.handle != handle) continue;
        if (s.local != g_cfg.ip || s.server != g_cfg.dns
#ifdef KOS_USER_NET_WEB
            || s.generation != tcp_generation
#endif
        ) s.result = KOS_SC_E_IO;
        if (s.result == KOS_SC_OK) address = s.address;
        if (s.result != KOS_SC_E_AGAIN) return s.result;
        const auto now = NowUs();
        if (now >= s.deadline) return s.result = KOS_SC_E_TIMEOUT;
        if (now < s.next_send || s.attempts >= 3) return KOS_SC_E_AGAIN;
        s.next_send = now + 250000u;
        uint8_t mac[6];
        const auto hop = next_hop(s.server);
        if (!hop) return s.result = KOS_SC_E_UNAVAILABLE;
        if (!arp_lookup(hop, mac)) {
            arp_send(1, BROADCAST, ZERO_MAC, hop);
            return KOS_SC_E_AGAIN;
        }
        uint8_t frame[ETH_HDR + IP_HDR + UDP_HDR + 272];
        auto* udp = frame + ETH_HDR + IP_HDR;
        const auto n = dns_build_query(s.name.text, s.id, DNS_TYPE_A, udp + UDP_HDR, 272);
        if (!n) return s.result = KOS_SC_E_ARGUMENT;
        wr16(udp, s.port); wr16(udp + 2, 53);
        wr16(udp + 4, static_cast<uint16_t>(UDP_HDR + n)); wr16(udp + 6, 0);
        ++s.attempts;
        if (ip_send(mac, s.server, PROTO_UDP, 64, frame, UDP_HDR + n)) s.sent = true;
        return KOS_SC_E_AGAIN;
    }
    return KOS_SC_E_HANDLE;
}

void release_user_dns(UserDns& s) {
#ifdef KOS_USER_NET_WEB
    if (s.port) user_dns_wire.Retire(s.port, NowUs());
#endif
    s = {};
}

int32_t CloseUserDns(uint32_t owner, uint32_t handle) {
    UserDnsGuard guard;
    for (auto& s : user_dns) {
        if (s.owner && s.owner == owner && s.handle == handle) {
            release_user_dns(s);
            return KOS_SC_OK;
        }
    }
    return KOS_SC_E_HANDLE;
}

void CancelUserDns(uint32_t owner) {
    UserDnsGuard guard;
    for (auto& s : user_dns) if (s.owner == owner) release_user_dns(s);
}
#endif

bool Resolve(const char* name, uint32_t* ip_out, uint32_t timeout_ms) {
    if (!name || !ip_out || !*name) return false;
    if (ParseIp(name, ip_out)) return true;
    if (str_ieq(name, "localhost")) { *ip_out = 0x7F000001u; return true; }
    if (!g_ready || g_cfg.dns == 0 || g_cfg.ip == 0) return false;

    DnsLock lock;
    if (!lock) return false;
    uint16_t id;
    if (!dns_exchange(g_cfg.dns, name, DNS_TYPE_A, timeout_ms, &id)) return false;
    IrqGuard g;
    uint32_t off, len;
    if (!dns_find_answer(g_dns.buf, g_dns.len, id, DNS_TYPE_A, &off, &len) || len != 4) return false;
    *ip_out = rd32(g_dns.buf + off);
    return true;
}

uint32_t QueryDns(const char* name, uint16_t qtype, uint16_t* id, uint8_t* out, uint32_t cap, uint32_t timeout_ms) {
    if (!name || !*name || !id || !out || !cap) return 0;
    if (!g_ready || g_cfg.dns == 0 || g_cfg.ip == 0) return 0;
    DnsLock lock;
    if (!dns_exchange(g_cfg.dns, name, qtype, timeout_ms, id)) return 0;
    IrqGuard g;
    if (g_dns.len > cap) return 0;
    copy(out, g_dns.buf, g_dns.len);
    return g_dns.len;
}

bool ResolveTxt(const char* name, char* out, uint32_t out_size, uint32_t timeout_ms) {
    return ResolveTxtVia(g_cfg.dns, name, out, out_size, timeout_ms);
}

bool ResolveTxtVia(uint32_t server, const char* name, char* out, uint32_t out_size,
                   uint32_t timeout_ms) {
    if (!name || !out || out_size == 0) return false;
    out[0] = 0;
    if (!g_ready || server == 0 || g_cfg.ip == 0) return false;

    DnsLock lock;
    if (!lock) return false;
    uint16_t id;
    if (!dns_exchange(server, name, DNS_TYPE_TXT, timeout_ms, &id)) return false;
    IrqGuard g;
    uint32_t off, len;
    if (!dns_find_answer(g_dns.buf, g_dns.len, id, DNS_TYPE_TXT, &off, &len)) return false;
    // Every TXT answer, one per line; each rdata is <length><bytes> strings.
    uint32_t k = 0;
    const uint8_t* m = g_dns.buf;
    const uint32_t mlen = g_dns.len;
    for (;;) {
        const uint32_t end = off + len;
        if (k && k + 1 < out_size) out[k++] = '\n';
        while (off < end) {
            uint32_t n = m[off++];
            for (uint32_t i = 0; i < n && off < end; ++i, ++off)
                if (k + 1 < out_size) out[k++] = (char)m[off];
        }
        // Next record: name, type, class, ttl, rdlength, rdata
        uint32_t pos = dns_skip_name(m, mlen, end);
        if (pos == 0 || pos + 10 > mlen) break;
        if (rd16(m + pos) != DNS_TYPE_TXT) break;
        len = rd16(m + pos + 8);
        off = pos + 10;
        if (off + len > mlen) break;
    }
    out[k] = 0;
    return k > 0;
}

bool ParseIp(const char* s, uint32_t* ip_out) {
    if (!s) return false;
    uint32_t ip = 0, part = 0;
    int dots = 0, digits = 0;
    for (; *s; ++s) {
        if (*s >= '0' && *s <= '9') {
            part = part * 10 + (uint32_t)(*s - '0');
            if (part > 255 || ++digits > 3) return false;
        } else if (*s == '.') {
            if (digits == 0 || ++dots > 3) return false;
            ip = (ip << 8) | part; part = 0; digits = 0;
        } else {
            return false;
        }
    }
    if (dots != 3 || digits == 0) return false;
    *ip_out = (ip << 8) | part;
    return true;
}

void FormatIp(uint32_t ip, char* out) {
    int k = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        uint32_t b = (ip >> shift) & 0xFF;
        if (b >= 100) out[k++] = (char)('0' + b / 100);
        if (b >= 10) out[k++] = (char)('0' + (b / 10) % 10);
        out[k++] = (char)('0' + b % 10);
        if (shift) out[k++] = '.';
    }
    out[k] = 0;
}


// ---------------------------------------------------------------- DHCP

namespace {

constexpr uint8_t DHCP_DISCOVER = 1, DHCP_OFFER = 2, DHCP_REQUEST = 3, DHCP_ACK = 5, DHCP_NAK = 6, DHCP_RELEASE = 7;

bool dhcp_option(const uint8_t* m, uint32_t len, uint8_t code, const uint8_t** val, uint32_t* vlen) {
    uint32_t pos = 240;
    while (pos < len) {
        const uint8_t c = m[pos];
        if (c == 255) break;
        if (c == 0) { ++pos; continue; }
        if (pos + 2 > len) break;
        const uint32_t n = m[pos + 1];
        if (pos + 2 + n > len) break;
        if (c == code) { *val = m + pos + 2; *vlen = n; return true; }
        pos += 2 + n;
    }
    return false;
}

uint32_t dhcp_opt_ip(const uint8_t* m, uint32_t len, uint8_t code) {
    const uint8_t* v; uint32_t n;
    return (dhcp_option(m, len, code, &v, &n) && n >= 4) ? rd32(v) : 0;
}

uint8_t dhcp_type(const uint8_t* m, uint32_t len) {
    const uint8_t* v; uint32_t n;
    return (dhcp_option(m, len, 53, &v, &n) && n == 1) ? v[0] : 0;
}

// DISCOVER/REQUEST broadcast; RELEASE is unicast from the leased address.
bool dhcp_send(uint8_t type, uint32_t xid, uint32_t req_ip, uint32_t server,
               const uint8_t* release_dst = nullptr) {
    static uint8_t frame[ETH_HDR + IP_HDR + UDP_HDR + 300];
    IrqGuard g;
    uint8_t* udp = frame + ETH_HDR + IP_HDR;
    uint8_t* b = udp + UDP_HDR;
    for (uint32_t i = 0; i < 300; ++i) b[i] = 0;
    b[0] = 1; b[1] = 1; b[2] = 6;                 // BOOTREQUEST, Ethernet, 6-byte MAC
    wr32(b + 4, xid);
    if (type == DHCP_RELEASE) wr32(b + 12, g_cfg.ip); // ciaddr: the address being released
    else wr16(b + 10, 0x8000);                    // ask for broadcast replies
    copy(b + 28, g_cfg.mac, 6);
    wr32(b + 236, 0x63825363);                    // magic cookie
    uint32_t o = 240;
    b[o++] = 53; b[o++] = 1; b[o++] = type;
    b[o++] = 61; b[o++] = 7; b[o++] = 1; copy(b + o, g_cfg.mac, 6); o += 6;
    if (req_ip) { b[o++] = 50; b[o++] = 4; wr32(b + o, req_ip); o += 4; }
    if (server) { b[o++] = 54; b[o++] = 4; wr32(b + o, server); o += 4; }
    if (type != DHCP_RELEASE) {
        b[o++] = 12; b[o++] = 3; b[o++] = 'k'; b[o++] = 'o'; b[o++] = 's';   // host name
        b[o++] = 55; b[o++] = 4; b[o++] = 1; b[o++] = 3; b[o++] = 6; b[o++] = 51;
    }
    b[o++] = 255;
    const uint32_t len = 300;                     // BOOTP minimum size
    wr16(udp + 0, 68);
    wr16(udp + 2, 67);
    wr16(udp + 4, (uint16_t)(UDP_HDR + len));
    wr16(udp + 6, 0);
    return ip_send(release_dst ? release_dst : BROADCAST, release_dst ? server : 0xFFFFFFFFu,
                   PROTO_UDP, 64, frame, UDP_HDR + len);
}

// Wait for a reply of type want (or a NAK); returns its type, 0 on timeout.
uint8_t dhcp_wait(uint8_t want, uint32_t timeout_ms) {
    const uint64_t t0 = NowUs();
    while (NowUs() - t0 < (uint64_t)timeout_ms * 1000u) {
        Poll();
        if (g_dhcp.done) {
            IrqGuard g;
            const uint8_t t = dhcp_type(g_dhcp.buf, g_dhcp.len);
            if (t == want || t == DHCP_NAK) return t;
            g_dhcp.done = false;                  // not ours to take: keep waiting
        }
        asm volatile("pause");
    }
    return 0;
}

} // namespace

bool ReleaseDhcp(const DhcpLease& lease) {
    // ConfigLease serializes callers on CPU0. Do not send a RELEASE for a
    // guessed/static address, a different interface state, or an active exchange.
    if (!g_ready || g_dhcp.active || !lease.ip || !lease.server || g_cfg.ip != lease.ip) return false;
    const auto hop = next_hop(lease.server);
    uint8_t mac[6];
    if (!hop || !arp_resolve(hop, mac, 350)) return false;
    if (g_dhcp.active || g_cfg.ip != lease.ip) return false;
    return dhcp_send(DHCP_RELEASE, static_cast<uint32_t>(rdtsc()), 0, lease.server, mac);
}

bool Dhcp(DhcpLease* out, uint32_t timeout_ms) {
    if (!out || !g_ready) return false;
    const uint32_t tries = 3;
    const uint32_t step = timeout_ms / (tries * 2) ? timeout_ms / (tries * 2) : 1;
    bool ok = false;
    for (uint32_t attempt = 0; attempt < tries && !ok; ++attempt) {
        const uint32_t xid = (uint32_t)rdtsc() ^ 0x4B4F5300u;     // "KOS"
        { IrqGuard g; g_dhcp.xid = xid; g_dhcp.done = false; g_dhcp.len = 0; g_dhcp.active = true; }

        if (!dhcp_send(DHCP_DISCOVER, xid, 0, 0) || dhcp_wait(DHCP_OFFER, step) != DHCP_OFFER) continue;
        uint32_t offered, server;
        {
            IrqGuard g;
            offered = rd32(g_dhcp.buf + 16);                      // yiaddr
            server = dhcp_opt_ip(g_dhcp.buf, g_dhcp.len, 54);
            if (!server) server = rd32(g_dhcp.buf + 20);          // siaddr
            g_dhcp.done = false;
        }
        if (!offered || !dhcp_send(DHCP_REQUEST, xid, offered, server) ||
            dhcp_wait(DHCP_ACK, step) != DHCP_ACK) continue;

        IrqGuard g;
        const uint8_t* m = g_dhcp.buf;
        const uint32_t len = g_dhcp.len;
        const uint32_t ack_ip = rd32(m + 16);
        const uint32_t ack_server = dhcp_opt_ip(m, len, 54);
        if (!ack_ip || ack_ip != offered || (ack_server && ack_server != server)) continue;
        out->ip = ack_ip;
        out->mask = dhcp_opt_ip(m, len, 1);
        out->gateway = dhcp_opt_ip(m, len, 3);
        out->dns = dhcp_opt_ip(m, len, 6);
        out->server = server;
        out->lease_s = dhcp_opt_ip(m, len, 51);
        if (!out->mask) {                                         // classful guess
            const uint32_t a = out->ip >> 24;
            out->mask = a < 128 ? 0xFF000000u : a < 192 ? 0xFFFF0000u : 0xFFFFFF00u;
        }
        ok = out->ip != 0;
    }
    { IrqGuard g; g_dhcp.active = false; }
    return ok;
}

} // namespace stack
} // namespace net
} // namespace kos


#ifdef KOS_TCP_LWIP
namespace kos::net::tcp_ipv4 {
Link ReadLink() { return stack::tcp_read_link(); }
SendResult Transmit(const Link& link, uint32_t destination, const uint8_t* ip,
                    uint16_t len, bool request_arp) {
    return stack::tcp_transmit(link, destination, ip, len, request_arp);
}
}
#endif
