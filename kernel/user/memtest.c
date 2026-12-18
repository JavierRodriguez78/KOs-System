#include <lib/libc/stdint.h>
#include <lib/libc/string.h>
#include <kos/user_syscall.h>

enum { PAGE = 4096, START = PAGE - 17, COUNT = 96, GAP = 7 };
static _Alignas(PAGE) uint8_t input[2 * PAGE], output[2 * PAGE];

static int say(const char* msg) {
    uint32_t len = strlen(msg);
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uint32_t)msg, len) == (int32_t)len;
}
static uint8_t pattern(unsigned i) {
    return (uint8_t)(i ^ (i >> 8));
}

int kos_user_memtest(int argc, char** argv) {
    if (argc != 1) {
        const int help = argc == 2 && strcmp(argv[1], "--help") == 0;
        return say("Usage: memtest [--help]\nTests private buffers, not physical RAM.\n") && help ? 0 : 1;
    }

    // One fixed page crossing only; no supplied sizes, addresses or privileges.
    uint8_t* src = input + START;
    uint8_t* dst = output + START;
    for (unsigned i = 0; i < COUNT + GAP; ++i) src[i] = pattern(i);

    int fill = memset(dst, 0xA5, COUNT + GAP) == dst;
    for (unsigned i = 0; i < COUNT + GAP; ++i) fill &= dst[i] == 0xA5;
    int copy = memcpy(dst, src, COUNT) == dst;
    for (unsigned i = 0; i < COUNT; ++i) copy &= dst[i] == pattern(i);
    copy &= dst[COUNT] == 0xA5 && dst[-1] == 0;
    int compare = memcmp(dst, src, COUNT) == 0;
    dst[COUNT - 1] = 0xFF;
    compare &= memcmp(src, dst, COUNT) < 0 && memcmp(dst, src, COUNT) > 0;
    const int find = memchr(src, pattern(18), COUNT) == src + 18 &&
                     memchr(src, 0xFF, COUNT) == 0;

    // Check both overlap directions independently with distinct source data.
    int back = memmove(src + GAP, src, COUNT) == src + GAP;
    for (unsigned i = 0; i < COUNT; ++i) back &= src[i + GAP] == pattern(i);
    for (unsigned i = 0; i < GAP; ++i) back &= src[i] == pattern(i);
    for (unsigned i = 0; i < COUNT + GAP; ++i) src[i] = pattern(i);
    int forward = memmove(src, src + GAP, COUNT) == src;
    for (unsigned i = 0; i < COUNT; ++i) forward &= src[i] == pattern(i + GAP);
    for (unsigned i = COUNT; i < COUNT + GAP; ++i) forward &= src[i] == pattern(i);

    // Independent byte expectations avoid one broken libc routine masking another.
    if (!say(fill ? "memset OK\n" : "memset FAIL\n") ||
        !say(copy ? "memcpy OK\n" : "memcpy FAIL\n") ||
        !say(compare ? "memcmp OK\n" : "memcmp FAIL\n") ||
        !say(find ? "memchr OK\n" : "memchr FAIL\n") ||
        !say(back ? "memmove backward OK\n" : "memmove backward FAIL\n") ||
        !say(forward ? "memmove forward OK\n" : "memmove forward FAIL\n"))
        return 1;
    return fill && copy && compare && find && back && forward &&
           say("memtest: OK (Ring 3, private page crossing)\n") ? 0 : 1;
}
