#include "web_entropy.h"
#include <kos/user_syscall.h>
#include <kos/user_entropy_test.h>
#include <lib/libc/string.h>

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
    const int fixture = !strcmp(argv[1], "fixture");
    const int trusted = !strcmp(argv[1], "trusted");
    unsigned char seed[65];
    for (unsigned i = 0; i < sizeof(seed); ++i) seed[i] = 0x5a;
    int rc = kos_web_drbg_entropy(0, seed, 32);
    if (trusted) {
        for (unsigned retry = 0; rc == KOS_SC_E_AGAIN && retry < 8; ++retry) {
            call(KOS_SC_YIELD, 0, 0, 0);
            rc = kos_web_drbg_entropy(0, seed, 32);
        }
        if (rc != KOS_SC_OK || seed[32] != 0x5a) return 2;
        for (unsigned retry = 0; retry < 8; ++retry) {
            rc = kos_web_drbg_entropy(0, seed, 64);
            if (rc != KOS_SC_E_AGAIN) break;
            call(KOS_SC_YIELD, 0, 0, 0);
        }
        if (rc != KOS_SC_OK || seed[64] != 0x5a) return 2;
        volatile unsigned char* wipe = seed;
        for (unsigned i = 0; i < sizeof(seed); ++i) wipe[i] = 0x5a;
        say("Trusted VM RDSEED requests succeeded");
    } else {
        if (rc != KOS_SC_E_UNAVAILABLE) return 2;
        say(kos_web_entropy_error(rc));
    }
    if (call(KOS_SC_ENTROPY, (uint32_t)(uintptr_t)seed, 64, 1) != KOS_SC_E_ARGUMENT ||
        call(KOS_SC_ENTROPY, (uint32_t)(uintptr_t)seed, 65, 0) != KOS_SC_E_ARGUMENT) return 3;
    for (unsigned i = 0; i < sizeof(seed); ++i) if (seed[i] != 0x5a) return 4;
    rc = call(KOS_SC_TEST_ENTROPY, (uint32_t)(uintptr_t)seed, 7, 2);
    if (rc != (fixture ? KOS_SC_E_AGAIN : KOS_SC_E_OPERATION)) return 5;
    for (unsigned i = 0; i < sizeof(seed); ++i) if (seed[i] != 0x5a) return 6;
    if (fixture) {
        if (call(KOS_SC_TEST_ENTROPY, (uint32_t)(uintptr_t)seed, 7, 1) != KOS_SC_OK) return 7;
        if (seed[0] != 0x11 || seed[3] != 0x44 || seed[4] != 0x12 || seed[6] != 0x33 ||
            seed[7] != 0x5a) return 8;
    }
    say("WEB ENTROPY PASS");
    return 0;
}
