#ifndef KOS_USER_TCP_TEST_H
#define KOS_USER_TCP_TEST_H
#include <kos/user_tcp.h>
/* Private test selectors; the default image does not implement these calls. */
#define KOS_SC_TEST_TCP_OPEN    53
#define KOS_SC_TEST_TCP_WRITE   54
#define KOS_SC_TEST_TCP_READ    55
#define KOS_SC_TEST_TCP_POLL    56
#define KOS_SC_TEST_TCP_CLOSE   57
#define KOS_SC_TEST_TCP_CANCEL  58
#define KOS_SC_TEST_TCP_LISTEN  80
#define KOS_SC_TEST_TCP_ACCEPT  81
#define KOS_TEST_TCP_MAX_BYTES KOS_USER_TCP_MAX_BYTES
typedef kos_user_tcp_result_t kos_test_tcp_result_t;
#endif
