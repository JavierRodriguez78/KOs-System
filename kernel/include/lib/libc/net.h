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

// Resolve a hostname (or dotted quad) to an IPv4 address. 0 on success.
int32_t kos_net_resolve(const char* name, uint32_t* ip_out);

// Time since the network clock was calibrated (boot). The microsecond
// counter wraps every ~71 minutes: use it only for differences.
uint32_t kos_uptime_ms(void);
uint32_t kos_uptime_us(void);

#ifdef __cplusplus
}
#endif

#endif // KOS_LIBC_NET_H
