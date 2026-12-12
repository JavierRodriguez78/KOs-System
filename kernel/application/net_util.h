// Small helpers shared by the network tools (ping, traceroute).
#ifndef KOS_APP_NET_UTIL_H
#define KOS_APP_NET_UTIL_H

#include <lib/libc/stdint.h>
#include <lib/libc/stdio.h>

static inline char* nu_put_uint(char* p, uint32_t v, int min_digits) {
    char t[12];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v);
    while (n < min_digits) t[n++] = '0';
    while (n) *p++ = t[--n];
    *p = 0;
    return p;
}

// "a.b.c.d" (out needs 16 bytes)
static inline void nu_format_ip(uint32_t ip, char* out) {
    char* p = out;
    for (int shift = 24; shift >= 0; shift -= 8) {
        p = nu_put_uint(p, (ip >> shift) & 0xFFu, 1);
        if (shift) *p++ = '.';
    }
    *p = 0;
}

// Microseconds as milliseconds with 3 decimals: "12.345" (out needs 16 bytes)
static inline void nu_format_ms(uint32_t us, char* out) {
    char* p = nu_put_uint(out, us / 1000u, 1);
    *p++ = '.';
    nu_put_uint(p, us % 1000u, 3);
}

static inline int nu_parse_uint(const char* s, uint32_t* out) {
    uint32_t v = 0;
    if (!s || !*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10u + (uint32_t)(*s - '0');
    }
    *out = v;
    return 1;
}

// 1 if the user pressed Ctrl+C or q
static inline int nu_interrupted(void) {
    int8_t c;
    while (kos_key_poll(&c)) {
        if (c == 3 || c == 'q' || c == 'Q') return 1;
    }
    return 0;
}

static inline void nu_drain_keys(void) {
    int8_t c;
    while (kos_key_poll(&c)) {}
}

#endif
