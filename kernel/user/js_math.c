/* libm for the bundled QuickJS (js_runtime.h, kernel/docs/browser-js.md).
 *
 * KOs runs on the x87 FPU. Scripts run with it rounding to double precision,
 * as ECMAScript requires (kos_js_fpu_double). The functions here switch it to
 * its 64-bit extended precision and use its own instructions: f2xm1, fyl2x,
 * fyl2xp1, fpatan, fsin, fcos, fptan, fscale and fprem. Each result is
 * computed with about 11 spare bits and then rounded once to double, which
 * keeps it within one unit in the last place.
 *
 * Rounding, truncation, fmod and sqrt are exact. The special cases (NaN,
 * infinities, signed zeros) follow C99 Annex F, on which ECMAScript's Math
 * relies; QuickJS handles the few places where the two differ (js_pow). */
#include <math.h>
#include <stdint.h>
#include "js_runtime.h"

typedef long double ext;

/* --- the control word ---------------------------------------------------- */

static unsigned short get_cw(void) {
    unsigned short cw;
    __asm__ volatile("fnstcw %0" : "=m"(cw) : : "memory");
    return cw;
}

static void set_cw(unsigned short cw) { __asm__ volatile("fldcw %0" : : "m"(cw) : "memory"); }

/* Precision control: 10b double, 11b extended. Rounding: to nearest. */
#define CW_DOUBLE(cw) (unsigned short)(((cw) & ~0xF00u) | 0x200u)
#define CW_EXTENDED(cw) (unsigned short)(((cw) & ~0xF00u) | 0x300u)

void kos_js_fpu_double(void) { set_cw(CW_DOUBLE(get_cw())); }

/* One rounding to double, whatever the precision control says */
static double to_double(ext r) {
    volatile double d = (double)r;
    return d;
}

/* The cores below run in extended precision. They are separate functions
 * that are never inlined: the call orders their arithmetic after the fldcw,
 * which an asm barrier alone does not do for values held in registers. */
#define EXTENDED1(name, core)                           \
    double name(double x) {                             \
        const unsigned short cw = get_cw();             \
        set_cw(CW_EXTENDED(cw));                        \
        const ext r = core(x);                          \
        set_cw(cw);                                     \
        return to_double(r);                            \
    }
#define EXTENDED2(name, core)                           \
    double name(double x, double y) {                   \
        const unsigned short cw = get_cw();             \
        set_cw(CW_EXTENDED(cw));                        \
        const ext r = core(x, y);                       \
        set_cw(cw);                                     \
        return to_double(r);                            \
    }
#define CORE static __attribute__((noinline)) ext

/* --- x87 instructions ---------------------------------------------------- */

static ext x_f2xm1(ext x) { ext r; __asm__("f2xm1" : "=t"(r) : "0"(x)); return r; }               /* 2^x - 1, |x| <= 1 */
static ext x_yl2x(ext y, ext x) { ext r; __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
static ext x_yl2xp1(ext y, ext x) { ext r; __asm__("fyl2xp1" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
static ext x_atan2(ext y, ext x) { ext r; __asm__("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
static ext x_scale(ext x, ext n) { ext r; __asm__("fscale" : "=t"(r) : "0"(x), "u"(n)); return r; }
static ext x_rndint(ext x) { ext r; __asm__("frndint" : "=t"(r) : "0"(x)); return r; }
static ext x_sqrt(ext x) { ext r; __asm__("fsqrt" : "=t"(r) : "0"(x)); return r; }
static ext x_sin(ext x) { ext r; __asm__("fsin" : "=t"(r) : "0"(x)); return r; }
static ext x_cos(ext x) { ext r; __asm__("fcos" : "=t"(r) : "0"(x)); return r; }
static ext x_tan(ext x) { ext r; __asm__("fptan\n\tfstp %%st(0)" : "=t"(r) : "0"(x)); return r; }
static ext x_ln2(void) { ext r; __asm__("fldln2" : "=t"(r)); return r; }
static ext x_lg2(void) { ext r; __asm__("fldlg2" : "=t"(r)); return r; }
static ext x_l2e(void) { ext r; __asm__("fldl2e" : "=t"(r)); return r; }
static ext x_pi(void) { ext r; __asm__("fldpi" : "=t"(r)); return r; }
/* Exact remainder with the dividend's sign (C fmod) */
static ext x_fmod(ext x, ext y) {
    ext r;
    __asm__("1:\n\tfprem\n\tfnstsw %%ax\n\tsahf\n\tjp 1b" : "=t"(r) : "0"(x), "u"(y) : "ax", "cc");
    return r;
}

/* --- bits ------------------------------------------------------------------ */

union bits { double d; uint64_t u; };

double fabs(double x) { union bits b = {x}; b.u &= ~(1ull << 63); return b.d; }
double copysign(double x, double y) {
    union bits a = {x}, s = {y};
    a.u = (a.u & ~(1ull << 63)) | (s.u & (1ull << 63));
    return a.d;
}

double trunc(double x) {
    union bits b = {x};
    const int e = (int)((b.u >> 52) & 0x7ff) - 1023;
    if (e >= 52) return x;                           /* integral, infinite or NaN */
    if (e < 0) return copysign(0.0, x);
    b.u &= ~((1ull << (52 - e)) - 1u);
    return b.d;
}

double floor(double x) {
    const double t = trunc(x);
    return t != x && x < 0 ? t - 1.0 : t;
}

double ceil(double x) {
    const double t = trunc(x);
    return t != x && x > 0 ? t + 1.0 : t;
}

/* Halfway cases away from zero */
double round(double x) {
    double t = trunc(x);
    const double d = x - t;                          /* exact */
    if (d >= 0.5) t += 1.0;
    else if (d <= -0.5) t -= 1.0;
    return t;
}

/* Halfway cases to even, as the FPU rounds */
long lrint(double x) {
    long r;
    __asm__("fistpl %0" : "=m"(r) : "t"((ext)x) : "st");
    return r;
}

double modf(double x, double *ip) {
    if (isnan(x)) { *ip = x; return x; }
    if (isinf(x)) { *ip = x; return copysign(0.0, x); }
    const double t = trunc(x);
    *ip = t;
    return copysign(x - t, x);
}

double fmin(double a, double b) {
    if (isnan(a)) return b;
    if (isnan(b)) return a;
    if (a == b) return signbit(a) ? a : b;           /* -0 < +0 */
    return a < b ? a : b;
}

double fmax(double a, double b) {
    if (isnan(a)) return b;
    if (isnan(b)) return a;
    if (a == b) return signbit(a) ? b : a;
    return a > b ? a : b;
}

double fmod(double x, double y) {
    if (isnan(x) || isnan(y) || isinf(x) || y == 0) return NAN;
    if (isinf(y) || x == 0) return x;
    const double r = to_double(x_fmod(x, y));
    return r == 0 ? copysign(0.0, x) : r;
}

/* Correctly rounded: fsqrt rounds once at double precision */
double sqrt(double x) {
    const unsigned short cw = get_cw();
    set_cw(CW_DOUBLE(cw));
    volatile double r = (double)x_sqrt(x);
    set_cw(cw);
    return r;
}

/* --- exponentials and logarithms ----------------------------------------- */

/* 2^t for any finite extended t */
static ext exp2_ext(ext t) {
    const ext n = x_rndint(t);
    return x_scale(x_f2xm1(t - n) + 1.0L, n);
}

/* e^x - 1 without cancellation near 0 */
static ext expm1_ext(ext x) {
    const ext t = x * x_l2e();
    if (t <= 1.0L && t >= -1.0L) return x_f2xm1(t);
    return exp2_ext(t) - 1.0L;
}

static ext log1p_ext(ext x) {
    if (x > -0.29L && x < 0.29L) return x_yl2xp1(x_ln2(), x);
    return x_yl2x(x_ln2(), 1.0L + x);
}

CORE exp_core(double x) {
    if (isnan(x)) return x;
    if (x > 1000) return INFINITY;
    if (x < -1000) return 0.0;
    return exp2_ext(x * x_l2e());
}
EXTENDED1(exp, exp_core)

CORE expm1_core(double x) {
    if (isnan(x)) return x;
    if (x > 1000) return INFINITY;
    if (x < -100) return -1.0;
    return expm1_ext(x);
}
EXTENDED1(expm1, expm1_core)

static ext log_special(double x, int *done) {
    *done = 1;
    if (isnan(x)) return x;
    if (x < 0) return NAN;
    if (x == 0) return -INFINITY;
    if (isinf(x)) return x;
    *done = 0;
    return 0;
}

CORE log_core(double x) { int done; ext r = log_special(x, &done); return done ? r : x_yl2x(x_ln2(), x); }
CORE log2_core(double x) { int done; ext r = log_special(x, &done); return done ? r : x_yl2x(1.0L, x); }
CORE log10_core(double x) { int done; ext r = log_special(x, &done); return done ? r : x_yl2x(x_lg2(), x); }
EXTENDED1(log, log_core)
EXTENDED1(log2, log2_core)
EXTENDED1(log10, log10_core)

CORE log1p_core(double x) {
    if (isnan(x)) return x;
    if (x < -1) return NAN;
    if (x == -1) return -INFINITY;
    if (isinf(x)) return x;
    return log1p_ext(x);
}
EXTENDED1(log1p, log1p_core)

static int is_integer(double y) { return trunc(y) == y; }
static int is_odd_integer(double y) {
    if (!is_integer(y) || fabs(y) >= 9007199254740992.0) return 0;   /* 2^53 and up are even */
    return fmod(y, 2.0) != 0;
}

CORE pow_core(double x, double y) {
    if (y == 0) return 1.0;
    if (x == 1) return 1.0;
    if (isnan(x) || isnan(y)) return NAN;
    if (isinf(y)) {
        const double ax = fabs(x);
        if (ax == 1) return 1.0;
        return (ax < 1) == (y < 0) ? INFINITY : 0.0;
    }
    const int odd = is_odd_integer(y);
    if (isinf(x)) {
        if (x > 0) return y < 0 ? 0.0 : INFINITY;
        if (y < 0) return odd ? -0.0 : 0.0;
        return odd ? -INFINITY : INFINITY;
    }
    if (x == 0) {
        if (y < 0) return odd ? copysign(INFINITY, x) : INFINITY;
        return odd ? x : 0.0;
    }
    if (x < 0 && !is_integer(y)) return NAN;
    const ext sign = x < 0 && odd ? -1.0L : 1.0L;
    const ext ax = fabs(x);
    /* Integral exponents by squaring: exact while the result fits 64 bits */
    if (is_integer(y) && fabs(y) <= 2147483648.0) {
        uint32_t n = (uint32_t)fabs(y);
        ext r = 1.0L, b = ax;
        for (;;) {
            if (n & 1u) r *= b;
            n >>= 1;
            if (!n) break;
            b *= b;
        }
        return sign * (y < 0 ? 1.0L / r : r);
    }
    const ext t = (ext)y * x_yl2x(1.0L, ax);
    if (t > 16400.0L) return sign * INFINITY;
    if (t < -16500.0L) return sign * 0.0L;
    return sign * exp2_ext(t);
}
EXTENDED2(pow, pow_core)

CORE cbrt_core(double x) {
    if (isnan(x) || isinf(x) || x == 0) return x;
    const ext ax = fabs(x);
    ext r = exp2_ext(x_yl2x(1.0L, ax) / 3.0L);
    r -= (r * r * r - ax) / (3.0L * r * r);          /* Newton, twice */
    r -= (r * r * r - ax) / (3.0L * r * r);
    return x < 0 ? -r : r;
}
EXTENDED1(cbrt, cbrt_core)

CORE hypot_core(double x, double y) {
    if (isinf(x) || isinf(y)) return INFINITY;       /* even with a NaN */
    if (isnan(x) || isnan(y)) return NAN;
    const ext a = x, b = y;
    return x_sqrt(a * a + b * b);                    /* the extended range cannot overflow */
}
EXTENDED2(hypot, hypot_core)

/* --- trigonometry ------------------------------------------------------------ */

/* The FPU reduces arguments with a 66-bit pi, which costs up to 10 ulp near
 * multiples of pi. Below 2^30 KOs reduces them itself: x - k pi/2 with pi/2
 * in three pieces (Cody and Waite), the first two short enough that k times
 * them is exact. fsin, fcos and fptan then see |r| <= pi/4. Larger arguments
 * keep the FPU's own reduction (modulo 2 pi past its 2^63 limit). */
static const ext PIO2_1 = 0xc90fdaa200000000p-63L;     /* 33 bits */
static const ext PIO2_2 = 0x85a308d300000000p-97L;     /* the next 33 */
static const ext PIO2_3 = 0x98cc51701b839a25p-132L;    /* the next 64 */
static const ext TWO_OVER_PI = 0xa2f9836e4e44152ap-64L;

/* r and the quadrant k mod 4; 0 when x is too large to reduce exactly */
static int reduce(double x, ext *r, unsigned *quadrant) {
    if (fabs(x) >= 1073741824.0) return 0;
    const ext k = x_rndint(x * TWO_OVER_PI);
    *r = (((ext)x - k * PIO2_1) - k * PIO2_2) - k * PIO2_3;
    *quadrant = (unsigned)(long)k & 3u;
    return 1;
}

static ext big(double x) {
    if (fabs(x) < 9.2233720368547758e18) return x;
    return x_fmod(x, 2.0L * x_pi());
}

CORE sin_core(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    if (x == 0) return x;                            /* keeps -0 */
    ext r;
    unsigned q;
    if (!reduce(x, &r, &q)) return x_sin(big(x));
    const ext v = q & 1u ? x_cos(r) : x_sin(r);
    return q & 2u ? -v : v;
}
CORE cos_core(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    ext r;
    unsigned q;
    if (!reduce(x, &r, &q)) return x_cos(big(x));
    const ext v = q & 1u ? x_sin(r) : x_cos(r);
    return (q + 1u) & 2u ? -v : v;                   /* quadrants 1 and 2 are negative */
}
CORE tan_core(double x) {
    if (isnan(x) || isinf(x)) return NAN;
    if (x == 0) return x;
    ext r;
    unsigned q;
    if (!reduce(x, &r, &q)) return x_tan(big(x));
    const ext t = x_tan(r);
    return q & 1u ? -1.0L / t : t;
}
EXTENDED1(sin, sin_core)
EXTENDED1(cos, cos_core)
EXTENDED1(tan, tan_core)

CORE asin_core(double x) {
    if (isnan(x)) return x;
    if (fabs(x) > 1) return NAN;
    const ext a = x;
    return x_atan2(a, x_sqrt((1.0L - a) * (1.0L + a)));
}
CORE acos_core(double x) {
    if (isnan(x)) return x;
    if (fabs(x) > 1) return NAN;
    const ext a = x;
    return x_atan2(x_sqrt((1.0L - a) * (1.0L + a)), a);
}
CORE atan_core(double x) { return isnan(x) ? x : x_atan2(x, 1.0L); }
CORE atan2_core(double y, double x) { return isnan(x) || isnan(y) ? NAN : x_atan2(y, x); }
EXTENDED1(asin, asin_core)
EXTENDED1(acos, acos_core)
EXTENDED1(atan, atan_core)
EXTENDED2(atan2, atan2_core)

/* --- hyperbolic functions -------------------------------------------------- */

CORE sinh_core(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax > 12000) return copysign(INFINITY, x);
    const ext em = expm1_ext(ax);
    const ext r = 0.5L * (em + em / (em + 1.0L));
    return x < 0 || (x == 0 && signbit(x)) ? -r : r;
}
CORE cosh_core(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax > 12000) return INFINITY;
    const ext e = exp2_ext(ax * x_l2e());
    return 0.5L * (e + 1.0L / e);
}
CORE tanh_core(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax > 22) return copysign(1.0, x);
    const ext em = expm1_ext(2.0L * ax);
    const ext r = em / (em + 2.0L);
    return signbit(x) ? -r : r;
}
EXTENDED1(sinh, sinh_core)
EXTENDED1(cosh, cosh_core)
EXTENDED1(tanh, tanh_core)

CORE asinh_core(double x) {
    if (isnan(x) || isinf(x) || x == 0) return x;
    const ext a = fabs(x);
    const ext r = a > 268435456.0L ? x_yl2x(x_ln2(), a) + x_ln2()
                                  : log1p_ext(a + a * a / (1.0L + x_sqrt(1.0L + a * a)));
    return x < 0 ? -r : r;
}
CORE acosh_core(double x) {
    if (isnan(x)) return x;
    if (x < 1) return NAN;
    if (isinf(x)) return x;
    const ext a = x;
    if (a > 268435456.0L) return x_yl2x(x_ln2(), a) + x_ln2();
    return log1p_ext((a - 1.0L) + x_sqrt((a - 1.0L) * (a + 1.0L)));
}
CORE atanh_core(double x) {
    if (isnan(x)) return x;
    const double ax = fabs(x);
    if (ax > 1) return NAN;
    if (ax == 1) return copysign(INFINITY, x);
    if (x == 0) return x;
    const ext a = ax;
    const ext r = 0.5L * log1p_ext(2.0L * a / (1.0L - a));
    return x < 0 ? -r : r;
}
EXTENDED1(asinh, asinh_core)
EXTENDED1(acosh, acosh_core)
EXTENDED1(atanh, atanh_core)
