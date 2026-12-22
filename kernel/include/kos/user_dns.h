#ifndef KOS_USER_DNS_H
#define KOS_USER_DNS_H
#include <kos/user_syscall.h>

/* DNS_TAKE: EBX owned handle, ECX result pointer, EDX sizeof(result).
   E_AGAIN: pending. E_HANDLE: not owned or stale. E_ADDRESS/E_ARGUMENT:
   output rejected. No result is consumed on these errors.
   OK: one terminal result was copied and the handle is now invalid. */
typedef struct kos_user_dns_result {
    int32_t status;  /* KOS_SC_OK, or the DNS query error */
    uint32_t ipv4;   /* Dotted-octet order; zero on failure */
} kos_user_dns_result_t;

#ifdef __cplusplus
static_assert(sizeof(kos_user_dns_result_t) == 8, "DNS result ABI");
#else
_Static_assert(sizeof(kos_user_dns_result_t) == 8, "DNS result ABI");
#endif

#if defined(__i386__) && !defined(__kcc__)
/* Private resolver API (explicit application grant): calls never wait for the network.
   start takes a byte length without the terminating NUL. */
static inline int32_t kos_user_dns_start(const char* name, uint32_t length, uint32_t timeout_ms) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_DNS_START),
                             (uint32_t)name, length, timeout_ms);
}

static inline int32_t kos_user_dns_take(uint32_t handle, kos_user_dns_result_t* result) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_DNS_TAKE),
                             handle, (uint32_t)result, sizeof(*result));
}

static inline int32_t kos_user_dns_cancel(uint32_t handle) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_DNS_CLOSE), handle, 0, 0);
}
#endif
#endif
