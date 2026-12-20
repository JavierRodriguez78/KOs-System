#include <lib/libc/string.h>
#include "web_runtime.h"

static _Alignas(16) uint8_t storage[64];

static int32_t call(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
}

int main(int argc, char** argv) {
    if (argc != 2 || !argv[1]) return 10;
    kos_web_arena arena = {storage, sizeof(storage), 0};
    if (kos_web_alloc(&arena, 1) != storage || kos_web_alloc(&arena, 48) != storage + 16 ||
        kos_web_alloc(&arena, 1) || arena.used != sizeof(storage)) return 11;
    kos_web_reset(&arena);
    if (kos_web_alloc(&arena, 0xffffffffu) || arena.used ||
        kos_web_alloc(&arena, sizeof(storage)) != storage) return 12;
    uint32_t value;
    const uint8_t valid[] = {0x41, 0xc3, 0xb1, 0xe2, 0x82, 0xac, 0xf0, 0x9f, 0x98, 0x80};
    const uint8_t invalid[][4] = {{0xc0,0x80,0,0}, {0xed,0xa0,0x80,0}, {0xf4,0x90,0x80,0x80},
                                  {0xe2,0x28,0xa1,0}, {0xe0,0x80,0x80,0}};
    if (kos_web_utf8(valid, 1, &value) != 1 || value != 0x41 ||
        kos_web_utf8(valid + 1, 2, &value) != 2 || value != 0xf1 ||
        kos_web_utf8(valid + 3, 3, &value) != 3 || value != 0x20ac ||
        kos_web_utf8(valid + 6, 4, &value) != 4 || value != 0x1f600 ||
        kos_web_utf8(valid + 6, 3, &value) != KOS_SC_E_ARGUMENT) return 13;
    for (unsigned i = 0; i < sizeof(invalid)/sizeof(*invalid); ++i) {
        if (kos_web_utf8(invalid[i], sizeof(invalid[i]), &value) != KOS_SC_E_ARGUMENT ||
            value != 0x1f600) return 14;
    }
    uint64_t before, after;
    if (kos_web_now_us(&before) || call(KOS_SC_SLEEP_TICKS, 3, 0, 0) < 0 ||
        kos_web_now_us(&after) || after <= before) return 15;
    for (unsigned i = 0; i < KOS_SC_HANDLE_LIMIT + 2; ++i) {
        if (kos_web_read(argv[1], storage, sizeof(storage)) != 8 ||
            memcmp(storage, "KOS WEB\n", 8)) return 16;
    }
    if (kos_web_read("/home/users/0/missing.txt", storage, sizeof(storage)) != KOS_SC_E_NOT_FOUND)
        return 17;
    volatile double width = 7.5, scale = 2.0;
    if ((int)(width * scale) != 15) return 18;
    static const char pass[] = "WEB RUNTIME PASS\n";
    if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)pass, sizeof(pass)-1) < 0)
        return 19;
    return 0;
}
