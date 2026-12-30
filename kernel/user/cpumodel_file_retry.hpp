#pragma once
#include <kos/user_syscall.h>

namespace cpumodel_io {
// The file ABI returns E_AGAIN before running the filesystem operation
// when its mounted filesystem lock is busy. Only retry read-only open
// and positioned reads (including size queries); never retry a partial
// read, an invalid handle, I/O error or a mutation.
struct RetryBudget {
    unsigned remaining=200;
};
constexpr unsigned MaxRetryPerCall=32;

template<class Invoke,class Sleep>
int32_t ReadOnlyCall(RetryBudget& budget,uint32_t op,uint32_t a,uint32_t b,uint32_t c,
                     Invoke invoke,Sleep sleep) {
    if((op!=KOS_SC_FILE_OPEN || b!=KOS_SC_OPEN_READ) && op!=KOS_SC_FILE_READ_AT)
        return KOS_SC_E_ARGUMENT;
    for(unsigned attempt=0;;++attempt) {
        const int32_t rc=invoke(op,a,b,c);
        if(rc!=KOS_SC_E_AGAIN || attempt>=MaxRetryPerCall || !budget.remaining) return rc;
        --budget.remaining;
        if(sleep()!=KOS_SC_OK) return rc;
    }
}
}
