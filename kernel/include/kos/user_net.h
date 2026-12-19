#ifndef KOS_USER_NET_H
#define KOS_USER_NET_H

#include <kos/user_syscall.h>
#include <lib/libc/net.h>

#define KOS_USER_PING_BYTES     20u
#define KOS_USER_PING_MAX       4u
#define KOS_USER_TRACE_MAX      30u
#define KOS_USER_TRACE_ICMP     0u
#define KOS_USER_TRACE_UDP      1u
#define KOS_USER_TRACE_RETRY    2u

typedef struct kos_trace_options {
    const char* host;
    uint8_t hops;
    uint8_t transport;  /* 0 = automatic, 1 = ICMP only, 2 = UDP only */
    uint8_t geo;
} kos_trace_options_t;

static inline int kos_trace_option_is(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

/* The trusted launcher and Ring 3 applet accept the same syntax. */
static inline const char* kos_ping_target(int argc, const char* const* argv, unsigned* count) {
    *count = KOS_USER_PING_MAX;
    if (argc == 2 && argv[1][0] && argv[1][0] != '-') return argv[1];
    if (argc != 4 || !kos_trace_option_is(argv[1], "-c")) return 0;
    const char* value = argv[2];
    if (value[0] < '1' || value[0] > '0' + (int)KOS_USER_PING_MAX || value[1] ||
        !argv[3][0] || argv[3][0] == '-') return 0;
    *count = (unsigned)(value[0] - '0');
    return argv[3];
}
static inline int kos_trace_parse(int argc, const char* const* argv, kos_trace_options_t* out) {
    out->host = 0;
    out->hops = KOS_USER_TRACE_MAX;
    out->transport = 0;
    out->geo = 1;
    uint8_t hop_option = 0;
    uint8_t geo_option = 0;
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (kos_trace_option_is(arg, "-m")) {
            if (hop_option || ++i >= argc) return 0;
            const char* val = argv[i];
            unsigned hops = 0;
            while (*val >= '0' && *val <= '9') {
                hops = 10u * hops + (unsigned)(*val++ - '0');
                if (hops > KOS_USER_TRACE_MAX) return 0;
            }
            if (*val || !hops) return 0;
            out->hops = (uint8_t)hops;
            hop_option = 1;
        } else if (kos_trace_option_is(arg, "-I") || kos_trace_option_is(arg, "-U")) {
            if (out->transport) return 0;
            out->transport = arg[1] == 'I' ? 1 : 2;
        } else if (kos_trace_option_is(arg, "--geo") || kos_trace_option_is(arg, "--no-geo")) {
            if (geo_option) return 0;
            geo_option = 1;
            out->geo = kos_trace_option_is(arg, "--geo");
        } else {
            if (!*arg || *arg == '-' || i != argc - 1) return 0;
            out->host = arg;
        }
    }
    return out->host != 0;
}

#define KOS_USER_NET_ADAPTER 1u
#define KOS_USER_NET_IPV4    2u

typedef struct kos_user_net_info {
    uint32_t size;
    uint32_t flags;
    /* a.b.c.d = (a<<24)|(b<<16)|(c<<8)|d */
    uint32_t ip, mask, gateway, dns;
    uint8_t mac[6];       /* active Ethernet address, not the factory address */
    uint8_t reserved[2];
} kos_user_net_info_t;

typedef struct kos_user_mac_status {
    uint32_t size;
    uint8_t active[6];
    uint8_t original[6];
} kos_user_mac_status_t;

#ifdef __cplusplus
static_assert(sizeof(kos_user_mac_status_t) == 16, "Ring 3 MAC snapshot layout");
static_assert(sizeof(kos_ping_result_t) == KOS_USER_PING_BYTES, "Ring 3 ping result layout");
static_assert(sizeof(kos_user_net_info_t) == 32, "Ring 3 network snapshot layout");
#else
_Static_assert(sizeof(kos_user_mac_status_t) == 16, "Ring 3 MAC snapshot layout");
_Static_assert(sizeof(kos_ping_result_t) == KOS_USER_PING_BYTES, "Ring 3 ping result layout");
_Static_assert(sizeof(kos_user_net_info_t) == 32, "Ring 3 network snapshot layout");
#endif

#if defined(__i386__)
static inline int32_t kos_user_mac_status(kos_user_mac_status_t* out) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_MAC_STATUS),
                             (uint32_t)(uintptr_t)out, sizeof(*out), 0);
}
static inline int32_t kos_user_net_info(kos_user_net_info_t* out) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_NET_INFO),
                             (uint32_t)(uintptr_t)out, sizeof(*out), 0);
}
static inline int32_t kos_user_proc_cancel(uint32_t pid) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_PROC_CANCEL), pid, 0, 0);
}
#endif
#endif
