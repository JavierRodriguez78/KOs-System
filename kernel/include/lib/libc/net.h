#ifndef KOS_LIBC_NET_H
#define KOS_LIBC_NET_H

// Application-facing network API (ICMP echo, DNS, monotonic clock).
// The TCP/IP stack lives in the kernel; apps reach it through the kernel
// syscall table (see src/lib/syscall_app_stubs.cpp). This header is plain C
// so it is shared by C apps, C++ apps and the kernel itself.
//
// IPv4 addresses are host-order integers: a.b.c.d == (a<<24)|(b<<16)|(c<<8)|d.

#include <lib/libc/stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Outcome of one ICMP echo probe (kos_ping_result_t.status)
#define KOS_PING_ERROR        (-1) // stack not ready or bad arguments
#define KOS_PING_REPLY          0  // echo reply from the destination
#define KOS_PING_TIMEOUT        1  // nothing came back in time
#define KOS_PING_TTL_EXCEEDED   2  // a router dropped it (ICMP time exceeded)
#define KOS_PING_UNREACHABLE    3  // ICMP destination unreachable (or no ARP answer)

typedef struct kos_ping_result {
    int32_t  status;     // KOS_PING_*
    uint32_t from_ip;    // who answered (destination or intermediate router)
    uint32_t rtt_us;     // round-trip time in microseconds
    uint8_t  ttl;        // TTL of the received IP packet
    uint8_t  icmp_type;  // ICMP type of the answer
    uint8_t  icmp_code;  // ICMP code of the answer
    uint8_t  reserved;
    uint16_t bytes;      // ICMP bytes received (header + payload)
    uint16_t reserved2;
} kos_ping_result_t;

// Send one ICMP echo request and wait for the matching answer.
// Returns the status (also stored in out->status).
int32_t kos_net_ping(uint32_t dst_ip, uint16_t ident, uint16_t seq, uint8_t ttl,
                     uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);

// Send one UDP datagram to dst:dport (from sport) and wait for the ICMP
// error it provokes, like classic traceroute: "time exceeded" from a router
// (KOS_PING_TTL_EXCEEDED) or "port unreachable" from the destination itself,
// reported as KOS_PING_REPLY. Same result fields as kos_net_ping.
int32_t kos_net_probe_udp(uint32_t dst_ip, uint16_t sport, uint16_t dport, uint8_t ttl,
                          uint16_t payload_len, uint32_t timeout_ms, kos_ping_result_t* out);

// Resolve a hostname (or dotted quad) to an IPv4 address. 0 on success.
int32_t kos_net_resolve(const char* name, uint32_t* ip_out);

// Where an address is (kos_geo_t.kind)
#define KOS_GEO_UNKNOWN  0  // lookup failed or no country data
#define KOS_GEO_PUBLIC   1  // country found; lat/lon is the country's label point
#define KOS_GEO_PRIVATE  2  // RFC 1918 / CGNAT / loopback / link-local: placed at
                            // this machine's own location (see kos_net_geo(0))

typedef struct kos_geo {
    char     cc[4];      // ISO 3166 alpha-2 country code ("" when unknown)
    uint32_t asn;        // origin autonomous system (0 when unknown)
    int16_t  lat;        // degrees * 100
    int16_t  lon;        // degrees * 100
    uint8_t  kind;       // KOS_GEO_*
    uint8_t  located;    // 1 when lat/lon are meaningful
    uint8_t  reserved[2];
} kos_geo_t;

// Locate an address (country level) through a DNS TXT query to Team Cymru's
// IP-to-ASN service. ip 0 locates this machine: its public subnet (or its DNS
// resolver) as seen by o-o.myaddr.l.google.com. Returns kind.
int32_t kos_net_geo(uint32_t ip, kos_geo_t* out);

// Route map window (graphics mode only). traceroute uses it to draw each hop.
// open: returns 0 when the window will be shown, -1 in text mode.
int32_t kos_routemap_open(const char* host, uint32_t dst_ip);
// One hop: ip 0 when nothing answered; rtt_us is the best of the probes.
int32_t kos_routemap_hop(uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status, const kos_geo_t* geo);
// The trace finished (reached = destination answered).
int32_t kos_routemap_done(int32_t reached);

// Time since the network clock was calibrated (boot). The microsecond
// counter wraps every ~71 minutes: use it only for differences.
uint32_t kos_uptime_ms(void);
uint32_t kos_uptime_us(void);

#ifdef __cplusplus
}
#endif

#endif // KOS_LIBC_NET_H
