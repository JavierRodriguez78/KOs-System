// Ceniza: small maths shared by the game modules. Plain C, no KOs calls, so
// the modules build with kcc for KOs (x87 floats, no libm) and with gcc for
// the host tests (kernel/tests/ceniza).
#ifndef CZ_COMMON_H
#define CZ_COMMON_H

#include <stdint.h>

#define CZ_PI      3.14159265f
#define CZ_TWO_PI  6.28318531f
#define CZ_HALF_PI 1.57079633f

// Floats to integers, rounded to the nearest. A cast would truncate, which
// on the x87 means switching its rounding mode there and back: slow when
// QEMU emulates it. Adding 1.5 * 2^52 instead leaves the integer in the low
// bits of the double (for |v| < 2^31)
static inline int32_t cz_round(float v) {
    union {
        double d;
        int32_t i[2];
    } u;
    u.d = (double)v + 6755399441055744.0;
    return u.i[0];
}

static inline float cz_absf(float x) { return x < 0.0f ? -x : x; }
static inline float cz_minf(float a, float b) { return a < b ? a : b; }
static inline float cz_maxf(float a, float b) { return a > b ? a : b; }
static inline float cz_clampf(float x, float lo, float hi) { return x < lo ? lo : x > hi ? hi : x; }
static inline int cz_clampi(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }

// Largest integer <= x, for |x| < 2^31
static inline int cz_floori(float x) {
    int i = (int)x;
    return x < (float)i ? i - 1 : i;
}

static inline float cz_sqrtf(float x) {
    if (x <= 0.0f) return 0.0f;
#if defined(__kcc__)
    return __builtin_sqrtf(x);
#elif defined(__i386__)
    float r;
    __asm__("fsqrt" : "=t"(r) : "0"(x));
    return r;
#else
    return __builtin_sqrtf(x);
#endif
}

// An angle brought to [-pi, pi]
static inline float cz_wrap_angle(float a) {
    if (a > CZ_PI || a < -CZ_PI) a -= CZ_TWO_PI * (float)cz_floori((a + CZ_PI) / CZ_TWO_PI);
    return a;
}

// Sine to about 1e-6 on any angle: range reduction, then a Taylor series on
// [-pi/2, pi/2]
static inline float cz_sinf(float x) {
    x = cz_wrap_angle(x);
    if (x > CZ_HALF_PI) x = CZ_PI - x;
    else if (x < -CZ_HALF_PI) x = -CZ_PI - x;
    const float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
}

static inline float cz_cosf(float x) { return cz_sinf(x + CZ_HALF_PI); }

// atan2 to about 0.005 rad: enough to turn a monster towards something
static inline float cz_atan2f(float y, float x) {
    const float ax = cz_absf(x), ay = cz_absf(y);
    if (ax == 0.0f && ay == 0.0f) return 0.0f;
    const float a = ax > ay ? ay / ax : ax / ay;
    const float s = a * a;
    float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
    if (ay > ax) r = CZ_HALF_PI - r;
    if (x < 0.0f) r = CZ_PI - r;
    return y < 0.0f ? -r : r;
}

// xorshift32: the game is the same for the same seed
typedef struct cz_rng { uint32_t s; } cz_rng;

static inline uint32_t cz_rand(cz_rng* r) {
    uint32_t x = r->s ? r->s : 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    r->s = x;
    return x;
}

// [0, 1)
static inline float cz_randf(cz_rng* r) { return (float)(cz_rand(r) >> 8) * (1.0f / 16777216.0f); }
// [lo, hi]
static inline int cz_rand_range(cz_rng* r, int lo, int hi) { return lo + (int)(cz_rand(r) % (uint32_t)(hi - lo + 1)); }

#endif
