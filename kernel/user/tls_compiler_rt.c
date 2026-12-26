/* The 64-bit division helpers GCC calls on i386, for the bundled Mbed TLS
   (kernel/docs/ipinfo-tls.md) and QuickJS (kernel/docs/browser-js.md). Protected programs link no libgcc; the kernel
   has its own copy (src/lib/compiler_rt.cpp). Division by zero gives 0. */
#include <stdint.h>

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t* rem);
uint64_t __udivdi3(uint64_t n, uint64_t d);
uint64_t __umoddi3(uint64_t n, uint64_t d);
int64_t __divdi3(int64_t a, int64_t b);
int64_t __moddi3(int64_t a, int64_t b);
int64_t __divmoddi4(int64_t a, int64_t b, int64_t* rem);

uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t* rem) {
    uint64_t q = 0, r = 0;
    if (!d) {
        if (rem) *rem = 0;
        return 0;
    }
    if (!(n >> 32) && !(d >> 32)) {          /* the common case: one 32-bit division */
        const uint32_t n32 = (uint32_t)n, d32 = (uint32_t)d;
        if (rem) *rem = n32 % d32;
        return n32 / d32;
    }
    /* Restoring division, from the highest set bit of n */
    int bit = 63;
    while (bit >= 0 && !((n >> bit) & 1u)) --bit;
    for (; bit >= 0; --bit) {
        r = (r << 1) | ((n >> bit) & 1u);
        if (r >= d) {
            r -= d;
            q |= (uint64_t)1 << bit;
        }
    }
    if (rem) *rem = r;
    return q;
}

uint64_t __udivdi3(uint64_t n, uint64_t d) { return __udivmoddi4(n, d, 0); }

uint64_t __umoddi3(uint64_t n, uint64_t d) {
    uint64_t r;
    __udivmoddi4(n, d, &r);
    return r;
}

static uint64_t magnitude(int64_t v) { return v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v; }

int64_t __divdi3(int64_t a, int64_t b) {
    const uint64_t q = __udivmoddi4(magnitude(a), magnitude(b), 0);
    return (a < 0) != (b < 0) ? (int64_t)((uint64_t)0 - q) : (int64_t)q;
}

int64_t __moddi3(int64_t a, int64_t b) {
    uint64_t r;
    __udivmoddi4(magnitude(a), magnitude(b), &r);
    return a < 0 ? (int64_t)((uint64_t)0 - r) : (int64_t)r;
}

int64_t __divmoddi4(int64_t a, int64_t b, int64_t* rem) {
    const int64_t q = __divdi3(a, b);
    if (rem) *rem = __moddi3(a, b);
    return q;
}
