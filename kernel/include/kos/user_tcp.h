#ifndef KOS_USER_TCP_H
#define KOS_USER_TCP_H
#include <kos/user_syscall.h>

#define KOS_USER_TCP_MAX_BYTES 512u

/* Provisional client and listener stream ABI, using the normal Ring 3
   version word. Requires the existing test-image grants.
   READ:   EBX handle, ECX timeout (0 or 100-5000 ms), EDX count (1-512).
   WRITE:  EBX handle, ECX source pointer, EDX count (1-512).
   POLL:   EBX handle, ECX result pointer, EDX sizeof(kos_user_tcp_result_t).
   CLOSE:  EBX handle, ECX=EDX=0; asynchronous orderly close.
   CANCEL: EBX handle, ECX=EDX=0; revoke handle and cancel its operations.
   POLL returns E_AGAIN until ready. On OK the reply is consumed. For READ,
   result/count are bytes copied (zero for EOF); for WRITE, result is accepted
   byte count (possibly partial), with count zero. Negative result is an error. */
/* Pilot listener: LISTEN_IPV4 takes EBX=port (only 19010), ECX=EDX=0.
   The kernel selects the fixture IPv4 address. A positive handle queues
   listen; poll for bind completion. ACCEPT uses EBX=listener, ECX=deadline
   (100-5000 ms), EDX=0; a successful poll returns the new stream handle.
   Both operations require the listener grant and are off in normal builds. */
typedef struct kos_user_tcp_result {
    int32_t result;
    uint32_t count;
    uint8_t bytes[KOS_USER_TCP_MAX_BYTES];
} kos_user_tcp_result_t;

#ifdef __cplusplus
static_assert(sizeof(kos_user_tcp_result_t) == 520, "TCP result ABI");
#else
_Static_assert(sizeof(kos_user_tcp_result_t) == 520, "TCP result ABI");
#endif
#endif
