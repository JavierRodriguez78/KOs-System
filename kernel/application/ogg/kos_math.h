/* The few <math.h> functions stb_vorbis needs, on the x87 FPU (#38).
 *
 * KOs programs have no libm. stb_vorbis calls these only while it reads a
 * file's setup header (the MDCT and window tables, codebook sizes), never
 * per sample, so they favour size over speed. Each thread has its own x87
 * state since #84, so they are safe in several programs at once.
 *
 * Precision is the x87's (64-bit mantissa) before the result is rounded to
 * double: within an ulp or two of libm over the ranges stb_vorbis uses
 * (tests/ogg checks them against the host's libm). fsin and fcos need
 * |x| < 2^63; stb_vorbis's arguments stay below 2*pi.
 *
 * Header-only (static inline) so the host tests can compare them too. */
#ifndef KOS_OGG_KOS_MATH_H
#define KOS_OGG_KOS_MATH_H

static inline double kos_sin(double x) {
    long double r = x;
    __asm__("fsin" : "+t"(r));
    return (double)r;
}

static inline double kos_cos(double x) {
    long double r = x;
    __asm__("fcos" : "+t"(r));
    return (double)r;
}

/* x * 2^e */
static inline double kos_ldexp(double x, int e) {
    long double r = x, n = (long double)e;
    __asm__("fscale" : "+t"(r) : "u"(n));
    return (double)r;
}

/* Rounds toward minus infinity: the control word's rounding set to "down"
   for the frndint, then put back */
static inline double kos_floor(double x) {
    long double r = x;
    unsigned short cw, down;
    __asm__ __volatile__("fnstcw %0" : "=m"(cw));
    down = (unsigned short)((cw & ~0x0C00u) | 0x0400u);
    __asm__ __volatile__("fldcw %1\n\tfrndint\n\tfldcw %2" : "+t"(r) : "m"(down), "m"(cw));
    return (double)r;
}

/* 2^y for any finite y: f2xm1 on the fraction (|f| <= 0.5), fscale by the
   integer part */
static inline long double kos_exp2l_(long double y) {
    long double i = y, f;
    __asm__("frndint" : "+t"(i));             /* nearest: f in [-0.5, 0.5] */
    f = y - i;
    __asm__("f2xm1" : "+t"(f));
    f += 1.0L;
    __asm__("fscale" : "+t"(f) : "u"(i));
    return f;
}

/* log2(x) for x > 0 */
static inline long double kos_log2l_(long double x) {
    long double one = 1.0L;
    __asm__("fyl2x" : "+t"(x) : "u"(one) : "st(1)");   /* st1 * log2(st0), pops */
    return x;
}

static inline double kos_log(double x) {
    if (!(x > 0)) return x == 0 ? -1.0 / 0.0 : 0.0 / 0.0;
    return (double)(kos_log2l_(x) * 0.693147180559945309417232121458L);
}

static inline double kos_exp(double x) {
    if (x > 1024.0) return 1.0 / 0.0;
    if (x < -1100.0) return 0.0;
    return (double)kos_exp2l_(x * 1.442695040888963407359924681001892137L);
}

/* x^y for x >= 0 (stb_vorbis only raises counts); x < 0 gives NaN unless
   y is 0 */
static inline double kos_pow(double x, double y) {
    long double p;
    if (y == 0) return 1.0;
    if (x == 0) return y > 0 ? 0.0 : 1.0 / 0.0;
    if (x < 0) return 0.0 / 0.0;
    p = y * kos_log2l_(x);
    if (p > 1024.0L) return 1.0 / 0.0;
    if (p < -1100.0L) return 0.0;
    return (double)kos_exp2l_(p);
}

#endif
