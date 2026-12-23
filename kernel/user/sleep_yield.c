#include <kos/sleep_command.h>
#include <kos/user_process_monitor.h>

static volatile uint32_t revision = 1; // writable ELF segment, W^X preserved
static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    // No retry loop on E_AGAIN: sleep either blocks in the scheduler or
    // reports a failure. Yield is exactly one syscall from the caller.
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static int print(const char* text, int code) {
    unsigned n = 0;
    while (text[n]) ++n;
    return call(KOS_SC_CONSOLE_WRITE,KOS_SC_STDOUT,(uint32_t)text,n) == (int32_t)n ? code : 2;
}
int main(int argc, char** argv) {
    uint16_t cs;
    __asm__ volatile ("movw %%cs, %0" : "=r"(cs));
    if ((cs & 3) != 3 || revision != 1) return 2;
#if KOS_YIELD_COMMAND
    (void)argv;
    if (argc != 1) return print("Usage: /bin/yield.uelf\n", 1);
    if (call(KOS_SC_YIELD,0,0,0) != KOS_SC_OK) return print("yield: scheduler unavailable\n", 3);
    return print("yield: child resumed\n", 0);
#else
    uint32_t ms;
    if (argc != 2 || !kos_sleep_parse_ms(argv[1], &ms)) return print("Usage: sleep <0..60000 ms>\n", 1);
    uint32_t left = kos_sleep_ticks(ms);
    while (left) {
        const uint32_t interval = left > KOS_USER_SLEEP_MAX ? KOS_USER_SLEEP_MAX : left;
        if (call(KOS_SC_SLEEP_TICKS,interval,0,0) != KOS_SC_OK)
            return print("sleep: scheduler unavailable\n", 3);
        left -= interval;
    }
    return print("sleep: completed\n", 0);
#endif
}
