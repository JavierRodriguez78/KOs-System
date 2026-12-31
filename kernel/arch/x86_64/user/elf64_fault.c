#include <kos/user_sdk64.h>
static volatile __UINT64_TYPE__ initialized = 1;
static volatile __UINT64_TYPE__ zeroed;
int main(__UINT64_TYPE__ argument) {
    if (initialized!=1 || zeroed!=0 || argument!=0) return 1;
    zeroed=1;
    __asm__ volatile("ud2");
    return 99;
}
