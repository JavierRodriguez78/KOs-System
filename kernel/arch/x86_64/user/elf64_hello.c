#include <kos/user_sdk64.h>

static volatile __UINT64_TYPE__ initialized = 0x123456789abcdef0ull;
static volatile __UINT64_TYPE__ zeroed[513]; // BSS crosses a page

int main(__UINT64_TYPE__ argument) {
    if (argument != 37 || initialized != 0x123456789abcdef0ull) return 1;
    for (unsigned i=0;i<513;i++) if (zeroed[i]) return 2;
    zeroed[512] = argument;
    if (kos64_yield() != 0 || zeroed[512] != argument) return 3;
    static const char message[] = "ELF64 SDK: static program OK\n";
    if (kos64_write(message,sizeof message-1) != (__INT64_TYPE__)(sizeof message-1)) return 4;
    return (int)argument;
}
