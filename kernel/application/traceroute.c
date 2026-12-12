// traceroute: show the routers a packet crosses on its way to a host.
//
// Usage: traceroute [-m MAX_HOPS] [-q PROBES] [-w SECONDS] HOST
// Sends ICMP echo probes with TTL 1, 2, 3... (like `traceroute -I` on Linux
// or `tracert` on Windows). Each router that drops a probe answers with ICMP
// "time exceeded", revealing its address; the destination answers the echo.

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/net.h>
#include "net_util.h"

static void print_usage(void) {
    kos_puts((const int8_t*)"Usage: traceroute [-m max_hops] [-q probes] [-w timeout] host\n");
    kos_puts((const int8_t*)"  -m max_hops  maximum TTL (default 30)\n");
    kos_puts((const int8_t*)"  -q probes    probes per hop (default 3)\n");
    kos_puts((const int8_t*)"  -w timeout   seconds to wait for each probe (default 2)\n");
}

int app_traceroute(void) {
    int32_t argc = kos_argc();
    uint32_t max_hops = 30, probes = 3, wait_ms = 2000;
    const uint32_t size = 32; // 60-byte IP packets, like Linux traceroute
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
            if (!nu_parse_uint(v, &n) || n == 0) {
                kos_printf((const int8_t*)"traceroute: invalid value for %s\n", a);
                return 1;
            }
            switch (a[1]) {
                case 'm': max_hops = n > 255 ? 255 : n; break;
                case 'q': probes = n > 10 ? 10 : n; break;
                case 'w': wait_ms = n * 1000u; break;
                default: print_usage(); return 1;
            }
            continue;
        }
        host = a;
    }
    if (!host) { print_usage(); return 1; }

    uint32_t dst = 0;
    if (kos_net_resolve(host, &dst) != 0) {
        kos_printf((const int8_t*)"traceroute: %s: Name or service not known\n", host);
        return 2;
    }
    char ip[16];
    nu_format_ip(dst, ip);
    kos_printf((const int8_t*)"traceroute to %s (%s), %u hops max, %u byte packets\n",
               host, ip, max_hops, size + 28);

    nu_drain_keys();
    const uint16_t ident = (uint16_t)(kos_uptime_us() ^ 0x5452); // "TR"
    uint16_t seq = 0;
    int reached = 0;

    for (uint32_t ttl = 1; ttl <= max_hops && !reached; ++ttl) {
        kos_printf((const int8_t*)"%s%u ", ttl < 10 ? " " : "", ttl);
        uint32_t last_from = 0;

        for (uint32_t q = 0; q < probes; ++q) {
            kos_ping_result_t r;
            kos_net_ping(dst, ident, ++seq, (uint8_t)ttl, (uint16_t)size, wait_ms, &r);

            if (r.status == KOS_PING_TIMEOUT || r.status == KOS_PING_ERROR) {
                kos_puts((const int8_t*)" *");
            } else {
                char from[16], ms[16];
                if (r.from_ip != last_from) {        // print each new responder once
                    nu_format_ip(r.from_ip, from);
                    kos_printf((const int8_t*)" %s", from);
                    last_from = r.from_ip;
                }
                nu_format_ms(r.rtt_us, ms);
                kos_printf((const int8_t*)"  %s ms", ms);
                if (r.status == KOS_PING_UNREACHABLE) {
                    kos_puts((const int8_t*)(r.icmp_code == 0 ? " !N" : r.icmp_code == 1 ? " !H" :
                                             r.icmp_code == 13 ? " !X" : " !"));
                    reached = 1;                     // nothing further will get through
                }
                if (r.status == KOS_PING_REPLY && r.from_ip == dst) reached = 1;
            }
            if (nu_interrupted()) { kos_puts((const int8_t*)"\n"); return 130; }
        }
        kos_puts((const int8_t*)"\n");
    }
    return reached ? 0 : 1;
}

#ifndef APP_EMBED
int main(void) {
    return app_traceroute();
}
#endif
