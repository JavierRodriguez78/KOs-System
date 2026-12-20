#include <lib/libc/string.h>
#include "web_runtime.h"
#include "web_utc.h"

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}
static void say(const char* line) {
    call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)line, strlen(line));
    const char* newline = "\n";
    call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)newline, 1);
}
int main(int argc, char** argv) {
    if (argc != 2) return 1;
    const unsigned expect = !strcmp(argv[1], "trusted") ? KOS_UTC_TRUSTED :
        !strcmp(argv[1], "invalid") ? KOS_UTC_RTC_INVALID :
        !strcmp(argv[1], "drift") ? KOS_UTC_DRIFT : KOS_UTC_NOT_CONFIGURED;
    kos_user_utc_info_t untouched = {.status = 123};
    if (call(KOS_SC_TRUSTED_UTC, (uint32_t)(uintptr_t)&untouched, sizeof(untouched)-1u, 0) !=
        KOS_SC_E_ARGUMENT || untouched.status != 123) return 2;
    uint64_t mono_before, mono_after;
    if (kos_web_now_us(&mono_before)) return 3;
    kos_web_utc_window window = {42, 42};
    const uint32_t status = kos_web_utc_for_certificates(&window);
    const char *why = kos_web_utc_error(status);
    if (why) say(why);
    if (status != expect) return 4;
    if (status == KOS_UTC_TRUSTED) {
        if (why || window.earliest < 1709212420ull || window.latest > 1709212560ull ||
            window.latest - window.earliest != 40) return 5;
    } else if (!why || window.earliest || window.latest) return 6;
    if (call(KOS_SC_SLEEP_TICKS, 3, 0, 0) < 0 ||
        kos_web_now_us(&mono_after) || mono_after <= mono_before) return 7;
    say("WEB UTC PASS");
    return 0;
}
