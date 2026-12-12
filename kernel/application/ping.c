// ping: send ICMP echo requests through the kernel IPv4 stack.
//
// Usage: ping [-c COUNT] [-i SECONDS] [-s SIZE] [-t TTL] [-W SECONDS] HOST
// HOST may be a hostname (resolved by DNS) or a dotted quad. Output follows
// the Linux iputils format. Ctrl+C or 'q' stops early and prints statistics.

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/net.h>
#include "net_util.h"

static void print_usage(void) {
    kos_puts((const int8_t*)"Usage: ping [-c count] [-i interval] [-s size] [-t ttl] [-W timeout] host\n");
    kos_puts((const int8_t*)"  -c count     stop after count replies (default 4, 0 = until Ctrl+C)\n");
    kos_puts((const int8_t*)"  -i interval  seconds between packets (default 1)\n");
    kos_puts((const int8_t*)"  -s size      payload bytes (default 56)\n");
    kos_puts((const int8_t*)"  -t ttl       IP time to live (default 64)\n");
    kos_puts((const int8_t*)"  -W timeout   seconds to wait for each reply (default 2)\n");
}

static uint32_t isqrt64(uint64_t v) {
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return (uint32_t)r;
}

// 64/32 division without libgcc (apps do not link __udivdi3).
static uint64_t div64(uint64_t n, uint32_t d) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; --i) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) { r -= d; q |= (uint64_t)1 << i; }
    }
    return q;
}

static const char* unreachable_text(uint8_t code) {
    switch (code) {
        case 0: return "Destination Net Unreachable";
        case 1: return "Destination Host Unreachable";
        case 2: return "Destination Protocol Unreachable";
        case 3: return "Destination Port Unreachable";
        case 4: return "Frag needed and DF set";
        case 13: return "Packet filtered";
        default: return "Destination Unreachable";
    }
}

int app_ping(void) {
    int32_t argc = kos_argc();
    uint32_t count = 4, interval_ms = 1000, size = 56, ttl = 64, wait_ms = 2000;
    const char* host = 0;

    for (int32_t i = 1; i < argc; ++i) {
        const char* a = (const char*)kos_argv(i);
        if (!a) continue;
        if (strcmp((const int8_t*)a, (const int8_t*)"-h") == 0 || strcmp((const int8_t*)a, (const int8_t*)"--help") == 0) {
            print_usage();
            return 0;
        }
        if (a[0] == '-' && a[1] && !a[2]) {
            const char* v = (i + 1 < argc) ? (const char*)kos_argv(++i) : 0;
            uint32_t n;
            if (!nu_parse_uint(v, &n)) { kos_printf((const int8_t*)"ping: invalid value for %s\n", a); return 1; }
            switch (a[1]) {
                case 'c': count = n; break;
                case 'i': interval_ms = n * 1000u; break;
                case 's': size = n; break;
                case 't': ttl = n; break;
                case 'W': wait_ms = n * 1000u; break;
                default: print_usage(); return 1;
            }
            continue;
        }
        host = a;
    }
    if (!host) { print_usage(); return 1; }
    if (size > 1472) { kos_puts((const int8_t*)"ping: packet size too large (max 1472)\n"); return 1; }
    if (ttl == 0 || ttl > 255) { kos_puts((const int8_t*)"ping: ttl out of range (1..255)\n"); return 1; }
    if (wait_ms == 0) wait_ms = 1000;

    uint32_t dst = 0;
    if (kos_net_resolve(host, &dst) != 0) {
        kos_printf((const int8_t*)"ping: %s: Name or service not known\n", host);
        return 2;
    }
    char ip[16];
    nu_format_ip(dst, ip);
    kos_printf((const int8_t*)"PING %s (%s) %u(%u) bytes of data.\n", host, ip, size, size + 28);

    // Drop keys typed before we started (e.g. the Enter that launched us).
    nu_drain_keys();

    const uint16_t ident = (uint16_t)(kos_uptime_us() ^ 0x4B4F); // "KO"
    uint32_t sent = 0, received = 0, errors = 0;
    uint32_t rtt_min = 0xFFFFFFFFu, rtt_max = 0;
    uint64_t rtt_sum = 0, rtt_sq = 0;
    const uint32_t start_ms = kos_uptime_ms();
    int stop = 0;

    for (uint32_t seq = 1; !stop && (count == 0 || seq <= count); ++seq) {
        const uint32_t t_send = kos_uptime_ms();
        kos_ping_result_t r;
        kos_net_ping(dst, ident, (uint16_t)seq, (uint8_t)ttl, (uint16_t)size, wait_ms, &r);
        ++sent;

        char from[16], ms[16];
        nu_format_ip(r.from_ip, from);
        switch (r.status) {
            case KOS_PING_REPLY:
                ++received;
                if (r.rtt_us < rtt_min) rtt_min = r.rtt_us;
                if (r.rtt_us > rtt_max) rtt_max = r.rtt_us;
                rtt_sum += r.rtt_us;
                rtt_sq += (uint64_t)r.rtt_us * r.rtt_us;
                nu_format_ms(r.rtt_us, ms);
                kos_printf((const int8_t*)"%u bytes from %s: icmp_seq=%u ttl=%u time=%s ms\n",
                           (uint32_t)r.bytes, from, seq, (uint32_t)r.ttl, ms);
                break;
            case KOS_PING_TTL_EXCEEDED:
                ++errors;
                kos_printf((const int8_t*)"From %s icmp_seq=%u Time to live exceeded\n", from, seq);
                break;
            case KOS_PING_UNREACHABLE:
                ++errors;
                kos_printf((const int8_t*)"From %s icmp_seq=%u %s\n", from, seq, unreachable_text(r.icmp_code));
                break;
            case KOS_PING_TIMEOUT:
                kos_printf((const int8_t*)"Request timeout for icmp_seq %u\n", seq);
                break;
            default:
                kos_puts((const int8_t*)"ping: network unavailable (no NIC or stack not configured)\n");
                stop = 1;
                break;
        }
        if (nu_interrupted()) break;

        // Pace the next probe like `ping -i`.
        if (!stop && (count == 0 || seq < count)) {
            while (kos_uptime_ms() - t_send < interval_ms) {
                if (nu_interrupted()) { stop = 1; break; }
            }
        }
    }

    const uint32_t elapsed = kos_uptime_ms() - start_ms;
    kos_printf((const int8_t*)"\n--- %s ping statistics ---\n", host);
    kos_printf((const int8_t*)"%u packets transmitted, %u received, ", sent, received);
    if (errors) kos_printf((const int8_t*)"+%u errors, ", errors);
    kos_printf((const int8_t*)"%u%% packet loss, time %ums\n",
               sent ? ((sent - received) * 100u) / sent : 0u, elapsed);
    if (received) {
        const uint32_t avg = (uint32_t)div64(rtt_sum, received);
        const uint64_t mean_sq = div64(rtt_sq, received);
        const uint64_t avg_sq = (uint64_t)avg * avg;
        const uint32_t mdev = mean_sq > avg_sq ? isqrt64(mean_sq - avg_sq) : 0;
        char a[16], b[16], c[16], d[16];
        nu_format_ms(rtt_min, a);
        nu_format_ms(avg, b);
        nu_format_ms(rtt_max, c);
        nu_format_ms(mdev, d);
        kos_printf((const int8_t*)"rtt min/avg/max/mdev = %s/%s/%s/%s ms\n", a, b, c, d);
    }
    return received ? 0 : 1;
}

#ifndef APP_EMBED
int main(void) {
    return app_ping();
}
#endif
