#ifndef KOS_USER_TCP_TEST_H
#define KOS_USER_TCP_TEST_H
#include <lib/libc/stdint.h>
/* Private test selectors; the default image does not implement these calls. */
#define KOS_SC_TEST_TCP_OPEN    53
#define KOS_SC_TEST_TCP_WRITE   54
#define KOS_SC_TEST_TCP_READ    55
#define KOS_SC_TEST_TCP_POLL    56
#define KOS_SC_TEST_TCP_CLOSE   57
#define KOS_SC_TEST_TCP_CANCEL  58
#define KOS_SC_TEST_TCP_LISTEN  80
#define KOS_SC_TEST_TCP_ACCEPT  81
#define KOS_TEST_TCP_MAX_BYTES 512u
/* READ: EBX handle, ECX timeout in ms (0 for a single attempt), EDX count. */
typedef struct kos_test_tcp_result {
    int32_t result;
    uint32_t count;
    uint8_t bytes[KOS_TEST_TCP_MAX_BYTES];
} kos_test_tcp_result_t;
#ifdef __cplusplus
static_assert(sizeof(kos_test_tcp_result_t) == 520, "private TCP result ABI");
#else
_Static_assert(sizeof(kos_test_tcp_result_t) == 520, "private TCP result ABI");
#endif
#endif
