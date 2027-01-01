#ifndef KOS_USER_TCP_H
#define KOS_USER_TCP_H
#include <kos/user_syscall.h>

#define KOS_USER_TCP_MAX_BYTES 512u

/* Provisional client and listener stream ABI, using the normal Ring 3
   version word. Requires a kernel-assigned network grant.
   READ:   EBX handle, ECX timeout (0 or 100-5000 ms), EDX count (1-512).
   WRITE:  EBX handle, ECX source pointer, EDX count (1-512).
   POLL:   EBX handle, ECX result pointer, EDX sizeof(kos_user_tcp_result_t).
   CLOSE:  EBX handle, ECX=EDX=0; asynchronous orderly close.
   CANCEL: EBX handle, ECX=EDX=0; revoke handle and cancel its operations.
   POLL returns E_AGAIN until ready. On OK the reply is consumed. For READ,
   result/count are bytes copied (zero for EOF); for WRITE, result is accepted
   byte count (possibly partial), with count zero. Negative result is an error. */
/* Pilot listener: LISTEN_IPV4 takes EBX=port (only 19010), ECX=EDX=0.
   The kernel selects the authorized address (127.0.0.1 in the local
   application profile, or the preconfigured private e1000 test address). A positive handle queues
   listen; poll for bind completion. ACCEPT uses EBX=listener, ECX=deadline
   (100-5000 ms), EDX=0; a successful poll returns the new stream handle.
   Both operations require the listener grant and are off unless explicitly
   enabled by the kernel build.
   Web server role (#615, normal image, kernel/docs/tcp-server-listen.md):
   LISTEN_IPV4 takes EBX=port, ECX=IPv4 address (127.0.0.1, the interface's
   address or 0 for every interface), EDX=0; the kernel authorizes each
   request by address, port and user. */
typedef struct kos_user_tcp_result {
    int32_t result;
    uint32_t count;
    uint8_t bytes[KOS_USER_TCP_MAX_BYTES];
} kos_user_tcp_result_t;

#if defined(__i386__) && !defined(__kcc__)
// Public typed wrappers. Positive opens are pending; poll for their result.
/* Connect is an explicit IPv4 endpoint, subject to the kernel profile. */
static inline int32_t kos_tcp_connect_ipv4(uint32_t ipv4, uint32_t port, uint32_t ms) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_CONNECT_IPV4), ipv4, port, ms);
}
static inline int32_t kos_tcp_local_connect(uint32_t ipv4, uint32_t port, uint32_t ms) {
    return kos_tcp_connect_ipv4(ipv4, port, ms);
}
static inline int32_t kos_tcp_local_listen(uint32_t port) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_LISTEN_IPV4), port, 0, 0);
}
static inline int32_t kos_tcp_local_accept(uint32_t listener, uint32_t ms) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_ACCEPT), listener, ms, 0);
}
static inline int32_t kos_tcp_read(uint32_t stream, uint32_t ms, uint32_t bytes) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_READ), stream, ms, bytes);
}
static inline int32_t kos_tcp_write(uint32_t stream, const void* bytes, uint32_t size) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_WRITE), stream, (uint32_t)(uintptr_t)bytes, size);
}
static inline int32_t kos_tcp_poll(uint32_t handle, kos_user_tcp_result_t* out) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_POLL), handle, (uint32_t)(uintptr_t)out, sizeof(*out));
}
static inline int32_t kos_tcp_close(uint32_t handle) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_CLOSE), handle, 0, 0);
}
static inline int32_t kos_tcp_cancel(uint32_t handle) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_TCP_CANCEL), handle, 0, 0);
}
#endif
#ifdef __cplusplus
static_assert(sizeof(kos_user_tcp_result_t) == 520, "TCP result ABI");
#else
_Static_assert(sizeof(kos_user_tcp_result_t) == 520, "TCP result ABI");
#endif
#endif
