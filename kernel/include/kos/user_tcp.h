#ifndef KOS_USER_TCP_H
#define KOS_USER_TCP_H
#include <kos/user_syscall.h>

#define KOS_USER_TCP_MAX_BYTES 512u

/* Provisional loopback-only client ABI, using the normal Ring 3 version word.
   READ:   EBX handle, ECX timeout (0 or 100-5000 ms), EDX count (1-512).
   WRITE:  EBX handle, ECX source pointer, EDX count (1-512).
   POLL:   EBX handle, ECX result pointer, EDX sizeof(kos_user_tcp_result_t).
   CLOSE:  EBX handle, ECX=EDX=0; asynchronous orderly close.
   CANCEL: EBX handle, ECX=EDX=0; revoke handle and cancel its operations.
   POLL returns E_AGAIN until ready. On OK the reply is consumed. For READ,
   result/count are bytes copied (zero for EOF); for WRITE, result is accepted
   byte count (possibly partial), with count zero. Negative result is an error. */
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
