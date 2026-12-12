// traceroute: show the routers a packet crosses on its way to a host.
//
// Usage: traceroute [-I | -U] [-m MAX_HOPS] [-q PROBES] [-w SECONDS] HOST
// Sends probes with TTL 1, 2, 3... Each router that drops one answers with
// ICMP "time exceeded", revealing its address.
//   -I  ICMP echo probes (like `traceroute -I` or Windows `tracert`); the
//       destination answers the echo.
//   -U  UDP probes to ports 33434+ (classic Linux traceroute); the destination
//       answers "port unreachable".
// By default ICMP is used, switching to UDP when the first hop is already the
// destination: a NAT that answers echoes itself (QEMU user networking with
// host ICMP sockets) hides the routers from ICMP but not from UDP.
//
// On the graphical desktop it also opens the "Route map" window: each hop is
// located (country and AS, via DNS TXT queries to Team Cymru's IP-to-ASN
// service), drawn on a world map and listed with its round-trip time.

#include <lib/libc/stdio.h>
#include <lib/libc/string.h>
#include <lib/libc/stdint.h>
#include <lib/libc/net.h>
#include "net_util.h"

static void print_usage(void) {
    kos_puts((const int8_t*)"Usage: traceroute [-I | -U] [-m max_hops] [-q probes] [-w timeout] host\n");
    kos_puts((const int8_t*)"  -I           ICMP echo probes\n");
    kos_puts((const int8_t*)"  -U           UDP probes (default: ICMP, UDP if a NAT hides the hops)\n");
    kos_puts((const int8_t*)"  -m max_hops  maximum TTL (default 30)\n");
    kos_puts((const int8_t*)"  -q probes    probes per hop (default 3)\n");
    kos_puts((const int8_t*)"  -w timeout   seconds to wait for each probe (default 2)\n");
}

enum { MODE_AUTO, MODE_ICMP, MODE_UDP };

// Locate a hop, append [CC ASn] to its terminal line and send it to the map.
static void report_hop(int map, uint32_t ttl, uint32_t ip, uint32_t rtt_us, int32_t status) {
    if (!map) return;
    kos_geo_t geo;
    geo.kind = KOS_GEO_UNKNOWN; geo.cc[0] = 0; geo.asn = 0; geo.located = 0;
    if (ip) {
        kos_net_geo(ip, &geo);
        if (geo.kind == KOS_GEO_PRIVATE) kos_puts((const int8_t*)"  [LAN]");
        else if (geo.cc[0] && geo.asn) kos_printf((const int8_t*)"  [%s AS%u]", geo.cc, geo.asn);
        else if (geo.asn) kos_printf((const int8_t*)"  [AS%u]", geo.asn);
    }
    kos_routemap_hop(ttl, ip, ip ? rtt_us : 0, status, &geo);
}

int app_traceroute(void) {
    int32_t argc = kos_argc();
    int mode = MODE_AUTO;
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
        if (strcmp((const int8_t*)a, (const int8_t*)"-I") == 0) { mode = MODE_ICMP; continue; }
        if (strcmp((const int8_t*)a, (const int8_t*)"-U") == 0) { mode = MODE_UDP; continue; }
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

    // Graphical desktop: draw the route on a map as it is discovered.
    const int map = (kos_routemap_open(host, dst) == 0);

    nu_drain_keys();
    const uint16_t ident = (uint16_t)(kos_uptime_us() ^ 0x5452); // "TR"
    uint16_t seq = 0;
    int reached = 0, arrived = 0;

    int udp = (mode == MODE_UDP);
    int nat = 0;            // auto mode found a NAT answering ICMP for the destination
    uint32_t silent = 0;    // consecutive hops with no answer
    uint32_t ttl;
    for (ttl = 1; ttl <= max_hops && !reached; ++ttl) {
        // Auto mode: a destination that answers at TTL 1 is a NAT answering
        // for it, unless UDP says the same. Retry the first hop with UDP.
        if (mode == MODE_AUTO && ttl == 1 && !udp) {
            kos_ping_result_t r;
            kos_net_ping(dst, ident, ++seq, 1, (uint16_t)size, wait_ms, &r);
            if (r.status == KOS_PING_REPLY && r.from_ip == dst) {
                kos_puts((const int8_t*)"(ICMP is answered by a NAT on the way: using UDP probes)\n");
                udp = 1;
                nat = 1;
            }
        }
        kos_printf((const int8_t*)"%s%u ", ttl < 10 ? " " : "", ttl);
        uint32_t last_from = 0, best_rtt = 0xFFFFFFFFu;
        int32_t hop_status = KOS_PING_TIMEOUT;

        for (uint32_t q = 0; q < probes; ++q) {
            kos_ping_result_t r;
            ++seq;
            if (udp) kos_net_probe_udp(dst, (uint16_t)(ident | 0x8000u), (uint16_t)(33434u + seq),
                                       (uint8_t)ttl, (uint16_t)size, wait_ms, &r);
            else kos_net_ping(dst, ident, seq, (uint8_t)ttl, (uint16_t)size, wait_ms, &r);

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
                if (r.rtt_us < best_rtt) best_rtt = r.rtt_us;
                // "Port unreachable" from the destination itself means it was
                // reached (how UDP traces end, and how NATs relay ICMP ones).
                if (r.status == KOS_PING_UNREACHABLE && r.from_ip == dst && r.icmp_code == 3)
                    r.status = KOS_PING_REPLY;
                hop_status = r.status;
                if (r.status == KOS_PING_UNREACHABLE) {
                    kos_puts((const int8_t*)(r.icmp_code == 0 ? " !N" : r.icmp_code == 1 ? " !H" :
                                             r.icmp_code == 13 ? " !X" : " !"));
                    reached = 1;                     // nothing further will get through
                }
                if (r.status == KOS_PING_REPLY && r.from_ip == dst) reached = arrived = 1;
            }
            if (nu_interrupted()) {
                kos_puts((const int8_t*)"\n");
                if (map) kos_routemap_done(0);
                return 130;
            }
        }

        report_hop(map, ttl, last_from, best_rtt, hop_status);
        kos_puts((const int8_t*)"\n");

        // Behind such a NAT the routers past it stay silent: stop probing them
        // and finish with the destination itself (below).
        silent = last_from ? 0 : silent + 1;
        if (nat && silent >= 3) { ++ttl; break; }
    }

    // The NAT still relays ICMP echoes end to end: show the destination as the
    // last hop, with its real round-trip time.
    if (nat && !reached) {
        kos_ping_result_t r;
        kos_net_ping(dst, ident, ++seq, 64, (uint16_t)size, wait_ms, &r);
        if (r.status == KOS_PING_REPLY && r.from_ip == dst) {
            char ms[16];
            nu_format_ms(r.rtt_us, ms);
            kos_printf((const int8_t*)"%s%u  %s  %s ms", ttl < 10 ? " " : "", ttl, ip, ms);
            report_hop(map, ttl, dst, r.rtt_us, KOS_PING_REPLY);
            kos_puts((const int8_t*)"\n(destination answered over ICMP; the routers before it are hidden by the NAT)\n");
            reached = arrived = 1;
        }
    }
    if (map) kos_routemap_done(arrived);
    return reached ? 0 : 1;
}

#ifndef APP_EMBED
int main(void) {
    return app_traceroute();
}
#endif
