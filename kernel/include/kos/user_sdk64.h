#ifndef KOS_USER_SDK64_H
#define KOS_USER_SDK64_H
// Minimal native x86-64 user SDK (#386), not a Linux/POSIX runtime.
#include <kos/user_syscall64.h>
#ifdef __cplusplus
extern "C" {
#endif
// Returns bytes written or a negative ABI error; maximum 128 bytes/call.
__INT64_TYPE__ kos64_write(const void* data, __UINT64_TYPE__ bytes);
__INT64_TYPE__ kos64_yield(void);
#ifdef __cplusplus
}
#endif
#endif
