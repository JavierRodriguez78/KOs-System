#include <cstdint>
#include <cassert>
#include <cstdio>
#include <initializer_list>
#define LIBC__STDINT_H
#include "cpumodel_file_retry.hpp"

using namespace cpumodel_io;
struct Script {
    unsigned calls=0,sleeps=0,again=0;
    int32_t result=0,sleep_result=KOS_SC_OK;
    uint32_t op=KOS_SC_FILE_READ_AT,a=91,b=33,c=KOS_SC_READ_AT_SIZE;
    int32_t run(RetryBudget& budget) {
        return ReadOnlyCall(budget,op,a,b,c,
            [&](uint32_t x,uint32_t y,uint32_t z,uint32_t w) {
                assert(x==op && y==a && z==b && w==c);
                return calls++<again?KOS_SC_E_AGAIN:result;
            },[&]{++sleeps;return sleep_result;});
    }
};
int main() {
    RetryBudget budget{};
    Script open{};open.op=KOS_SC_FILE_OPEN;open.b=KOS_SC_OPEN_READ;open.c=0;open.again=1;open.result=12;
    // The original one-shot call would return E_AGAIN, report read-error,
    // and never even get the file size. The production retry succeeds.
    assert(open.run(budget)==12 && open.calls==2 && open.sleeps==1 && budget.remaining==199);
    Script size{};size.again=2;assert(size.run(budget)==0 && size.calls==3 && size.sleeps==2);
    Script data{};data.again=3;data.result=1636;assert(data.run(budget)==1636 && data.calls==4 && data.sleeps==3);
    assert(budget.remaining==194);
    for(int32_t err:{KOS_SC_E_NOT_FOUND,KOS_SC_E_ACCESS,KOS_SC_E_IO,KOS_SC_E_HANDLE,KOS_SC_E_ADDRESS,KOS_SC_E_UNSUPPORTED}) {
        Script permanent{};permanent.result=err;const auto before=budget.remaining;
        assert(permanent.run(budget)==err && permanent.calls==1 && !permanent.sleeps && before==budget.remaining);
    }
    Script partial{};partial.result=100;
    assert(partial.run(budget)==100 && partial.calls==1 && !partial.sleeps);
    Script busy{};busy.again=500;
    assert(busy.run(budget)==KOS_SC_E_AGAIN && busy.calls==MaxRetryPerCall+1 && busy.sleeps==MaxRetryPerCall);
    RetryBudget small{2};Script exhausted{};exhausted.again=500;
    assert(exhausted.run(small)==KOS_SC_E_AGAIN && exhausted.calls==3 && exhausted.sleeps==2 && !small.remaining);
    Script after{};after.again=1;assert(after.run(small)==KOS_SC_E_AGAIN && after.calls==1 && !after.sleeps);
    Script no_sleep{};no_sleep.again=1;no_sleep.sleep_result=KOS_SC_E_CONTEXT;
    assert(no_sleep.run(budget)==KOS_SC_E_AGAIN && no_sleep.calls==1 && no_sleep.sleeps==1);
    Script write{};write.op=KOS_SC_FILE_WRITE;
    assert(write.run(budget)==KOS_SC_E_ARGUMENT && !write.calls && !write.sleeps);
    open={};open.op=KOS_SC_FILE_OPEN;open.b=KOS_SC_OPEN_APPEND;
    assert(open.run(budget)==KOS_SC_E_ARGUMENT && !open.calls);
    std::puts("cpumodel read-only busy lock: open/size/data retry, shared budget, permanent and partial errors PASS");
}
