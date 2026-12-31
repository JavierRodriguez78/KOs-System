/* The minimal x86-64 Ring 3 library (#386): system calls of
 * kos/user_syscall64.h and the few helpers a freestanding program needs.
 * See kos/libkos64.h. */
#include <kos/libkos64.h>
#include <kos/user_sdk64.h>

static kos_i64 sc(kos_u64 op, kos_u64 a, kos_u64 b, kos_u64 c) {
    return kos64_syscall3(KOS64_SC_ENCODE(KOS64_SC_ABI_VERSION, op), a, b, c);
}

kos_i64 kos_write(const void* text, kos_size_t bytes) {
    const char* p = (const char*)text;
    kos_size_t done = 0;
    while (done < bytes) {
        kos_size_t n = bytes - done;
        if (n > KOS64_SC_MAX_WRITE) n = KOS64_SC_MAX_WRITE;
        const kos_i64 r = sc(KOS64_SC_CONSOLE_WRITE, KOS64_SC_STDOUT, (kos_u64)(p + done), n);
        if (r < 0) return r;
        done += n;
    }
    return (kos_i64)done;
}

kos_i64 kos_puts(const char* text) { return kos_write(text, strlen(text)); }

void kos_exit(int code) {
    sc(KOS64_SC_EXIT, (kos_u64)(code & 0xFF), 0, 0);
    for (;;) __asm__ volatile("ud2");           /* EXIT never returns */
}

kos_i64 kos_yield(void) { return sc(KOS64_SC_YIELD, 0, 0, 0); }

/* Existing SDK entry points from #640 retain their single-call ABI. */
kos_i64 kos64_write(const void* data, kos_u64 bytes) {
    return sc(KOS64_SC_CONSOLE_WRITE, KOS64_SC_STDOUT, (kos_u64)data, bytes);
}
kos_i64 kos64_yield(void) { return kos_yield(); }
kos_i64 kos_sleep_ticks(kos_u64 ticks) { return sc(KOS64_SC_SLEEP_TICKS, ticks, 0, 0); }
kos_i64 kos_uptime_ms(void) { return sc(KOS64_SC_UPTIME, 0, 0, 0); }
kos_i64 kos_spawn(kos_u64 program, kos_u64 arg) { return sc(KOS64_SC_SPAWN, program, arg, 0); }
kos_i64 kos_wait(kos_u64 pid, kos64_wait_t* record) {
    return sc(KOS64_SC_WAIT, pid, (kos_u64)record, sizeof *record);
}

kos_size_t kos_format_dec(char* buf, kos_u64 value) {
    char t[20];
    kos_size_t n = 0, i = 0;
    do { t[n++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (n) buf[i++] = t[--n];
    return i;
}

kos_size_t kos_format_hex(char* buf, kos_u64 value) {
    kos_size_t i = 0;
    int shift = 60;
    buf[i++] = '0';
    buf[i++] = 'x';
    while (shift > 0 && !((value >> shift) & 0xF)) shift -= 4;
    for (; shift >= 0; shift -= 4) buf[i++] = "0123456789abcdef"[(value >> shift) & 0xF];
    return i;
}

kos_i64 kos_put_dec(kos_u64 value) {
    char b[20];
    return kos_write(b, kos_format_dec(b, value));
}

kos_i64 kos_put_hex(kos_u64 value) {
    char b[18];
    return kos_write(b, kos_format_hex(b, value));
}

void* memset(void* dst, int c, kos_size_t n) {
    unsigned char* d = (unsigned char*)dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

void* memcpy(void* dst, const void* src, kos_size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    while (n--) *d++ = *s++;
    return dst;
}

void* memmove(void* dst, const void* src, kos_size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    if (d < s) while (n--) *d++ = *s++;
    else while (n--) d[n] = s[n];
    return dst;
}

int memcmp(const void* a, const void* b, kos_size_t n) {
    const unsigned char *p = (const unsigned char*)a, *q = (const unsigned char*)b;
    for (; n; --n, ++p, ++q)
        if (*p != *q) return *p < *q ? -1 : 1;
    return 0;
}

kos_size_t strlen(const char* s) {
    kos_size_t n = 0;
    while (s[n]) ++n;
    return n;
}
