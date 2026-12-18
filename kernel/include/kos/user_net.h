#ifndef KOS_USER_NET_H
#define KOS_USER_NET_H

#include <kos/user_syscall.h>
#include <lib/libc/net.h>

#define KOS_USER_PING_BYTES     20u
#define KOS_USER_PING_MAX       4u
#define KOS_USER_TRACE_MAX      8u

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
