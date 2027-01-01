#pragma once
#include <kos/user_syscall.h>

// Common Ring 3 console and bounded diagnostic helpers.
static inline int print(const char* line) {
    uint32_t len = 0;
    while (line[len]) ++len;
    return kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_WRITE),
                            KOS_SC_STDOUT, (uintptr_t)line, len) == (int32_t)len;
}

// Pointer-sized arguments (#389): the same source builds for i386 and x86-64
static inline int32_t call(uint32_t op, uintptr_t a, uintptr_t b, uintptr_t c) {
    for (uint32_t attempt = 0; attempt < 120000; ++attempt) {
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, op), a, b, c);
        if (status != KOS_SC_E_AGAIN) return status;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return KOS_SC_E_AGAIN;
}

static inline int eq(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static inline uint32_t length(const char* text) {
    uint32_t count = 0;
    while (text[count]) ++count;
    return count;
}
static inline int show_ip(const char* label, uint32_t address) {
    char text[17]; uint32_t n = 0;
    for (int shift = 24; shift >= 0; shift -= 8) {
        const uint32_t v = (address >> shift) & 255u;
        if (v >= 100) text[n++] = (char)('0' + v / 100u);
        if (v >= 10) text[n++] = (char)('0' + (v / 10u) % 10u);
        text[n++] = (char)('0' + v % 10u);
        text[n++] = shift ? '.' : '\n';
    }
    text[n] = 0;
    return print(label) && print(text);
}

// Stream each argument in syscall-sized pieces without using kernel pointers.
static inline int emit(const char* text) {
    for (uint32_t left = length(text); left;) {
        const uint32_t n = left < KOS_SC_MAX_WRITE ? left : KOS_SC_MAX_WRITE;
        if (call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uintptr_t)text, n) != (int32_t)n)
            return 0;
        text += n;
        left -= n;
    }
    return 1;
}

static inline int emit_size(uint32_t size) {
    char text[11];
    char* pos = text + sizeof(text) - 1;
    *pos = 0;
    do { *--pos = '0' + size % 10u; size /= 10u; } while (size);
    return emit(pos);
}

static inline int parse_ipv4(const char* s, uint32_t* ip) {
    uint32_t addr = 0;
    for (unsigned part = 0; part < 4; ++part) {
        uint32_t n = 0, digits = 0;
        while (*s >= '0' && *s <= '9') {
            n = n * 10u + (uint32_t)(*s++ - '0');
            if (++digits > 3 || n > 255) return 0;
        }
        if (!digits || *s != (part == 3 ? '\0' : '.')) return 0;
        addr = (addr << 8) | n;
        if (part != 3) ++s;
    }
    *ip = addr;
    return 1;
}

static inline int ping_stopped(void) {
    for (unsigned i = 0; i < 8; ++i) {
        const int32_t key = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_CONSOLE_READ),
                                               KOS_SC_STDIN, 0, 0);
        if (key < 0) break;
        if (key == 'q' || key == 'Q' || key == 3) return 1;
    }
    return 0;
}

static inline int ping_sleep(uint32_t ticks) {
    for (unsigned i = 0; i < 8; ++i) {
        const int32_t status = kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_SLEEP_TICKS),
                                                 ticks, 0, 0);
        if (status != KOS_SC_E_AGAIN) return status == KOS_SC_OK;
        kos_user_syscall3(KOS_SC_ENCODE(KOS_SC_ABI_VERSION, KOS_SC_YIELD), 0, 0, 0);
    }
    return 0;
}
