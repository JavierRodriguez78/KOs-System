#include <kos/user_sdk64.h>

__INT64_TYPE__ kos64_write(const void* data, __UINT64_TYPE__ bytes) {
    return kos64_syscall3(KOS64_SC_ENCODE(KOS64_SC_ABI_VERSION,KOS64_SC_CONSOLE_WRITE),
                         KOS64_SC_STDOUT,(__UINT64_TYPE__)data,bytes);
}

__INT64_TYPE__ kos64_yield(void) {
    return kos64_syscall3(KOS64_SC_ENCODE(KOS64_SC_ABI_VERSION,KOS64_SC_YIELD),0,0,0);
}
