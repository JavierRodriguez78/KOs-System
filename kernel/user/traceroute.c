#include <kos/user_net.h>
#include "diagnostic_io.h"

// A dedicated protected executable: no other applet dispatch.
static volatile uint32_t trace_revision = 1;

static int32_t trace_probe(uint32_t dst, unsigned method, kos_ping_result_t* reply) {
    if (ping_stopped()) return KOS_SC_E_CANCELLED;
    const int32_t begin = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TRACE_START),
                                           dst, method, 0);
    if (begin != KOS_SC_OK) return begin;
    for (unsigned poll = 0; poll < 110; ++poll) {
        if (ping_stopped()) return KOS_SC_E_CANCELLED;
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PING_POLL),
                                                (uint32_t)reply, KOS_USER_PING_BYTES, 0);
        if (status != KOS_SC_E_AGAIN) return status;
        if (!ping_sleep(1)) break;
    }
    return KOS_SC_E_TIMEOUT;
}

static int trace_error(int32_t error) {
    if (error == KOS_SC_E_CANCELLED) emit("traceroute: stopped\n");
    else if (error == KOS_SC_E_AGAIN) emit("traceroute: busy; retry shortly\n");
    else if (error == KOS_SC_E_ARGUMENT) emit("traceroute: invalid unicast destination\n");
    else if (error == KOS_SC_E_UNAVAILABLE) emit("traceroute: network unavailable\n");
    else emit("traceroute: probe unavailable\n");
    return 1;
}

static int traceroute_command(int argc, char** argv) {
    const char* usage = "Usage: traceroute [-I|-U] [-m 1..30] [--geo|--no-geo] HOST\n"
                        "ICMP by default; retry with UDP if the destination replies at hop 1.\n"
                        "Graphical map: public hop countries via Team Cymru DNS by default; --no-geo disables it. q stops.\n";
    if (argc == 2 && (eq(argv[1], "-h") || eq(argv[1], "--help"))) return emit(usage) ? 0 : 1;
    kos_trace_options_t options;
    uint32_t dst = 0;
    if (!kos_trace_parse(argc, (const char* const*)argv, &options) || !parse_ipv4(options.host, &dst)) {
        emit(usage);
        return 1;
    }
    if (!show_ip("traceroute (Ring 3) to ", dst)) return 1;

    const int automatic = options.transport == 0;
    unsigned method = options.transport == 2 ? KOS_USER_TRACE_UDP : KOS_USER_TRACE_ICMP;
    int early_echo = 0;
    kos_user_net_info_t network;
    const int on_link = (dst >> 24) == 127u ||
        (kos_user_net_info(&network) == KOS_SC_OK && network.ip && network.mask &&
         (dst & network.mask) == (network.ip & network.mask));

    for (unsigned hop = 1; hop <= options.hops; ++hop) {
        kos_ping_result_t reply;
        int32_t status = trace_probe(dst, method, &reply);
        if (status != KOS_SC_OK) return trace_error(status);
        if (automatic && !on_link && hop == 1 && reply.status == KOS_PING_REPLY) {
            early_echo = 1;
            if (!emit("ICMP replied at hop 1; retrying with UDP.\n") || !ping_sleep(26)) return 1;
            status = trace_probe(dst, KOS_USER_TRACE_RETRY, &reply);
            if (status != KOS_SC_OK) return trace_error(status);
            method = KOS_USER_TRACE_UDP;
        }
        if (!emit_size(hop) || !emit("  ")) return 1;
        if (reply.status == KOS_PING_TIMEOUT) {
            if (!emit("* (timeout)\n")) return 1;
        } else if (reply.status == KOS_PING_UNREACHABLE) {
            if (reply.from_ip && !show_ip("Unreachable from ", reply.from_ip)) return 1;
            emit("Destination unreachable by this probe\n");
            if (early_echo) emit("Destination replied to ICMP; UDP route incomplete.\n");
            return 1;
        } else if (reply.status == KOS_PING_REPLY || reply.status == KOS_PING_TTL_EXCEEDED) {
            if (!show_ip(reply.status == KOS_PING_REPLY ? "Reached " : "Hop ", reply.from_ip) ||
                !emit("RTT: ") || !emit_size(reply.rtt_us) || !emit(" us\n")) return 1;
            if (reply.status == KOS_PING_REPLY) return 0;
        } else { emit("traceroute: could not send probe\n"); return 1; }
        if (hop < options.hops && !ping_sleep(32)) return 1;
    }
    emit(early_echo ? "Destination replied to ICMP; UDP route incomplete.\n"
                    : "traceroute: destination not reached\n");
    return 1;
}

int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || trace_revision != 1) return 1;
    return traceroute_command(argc, argv);
}
