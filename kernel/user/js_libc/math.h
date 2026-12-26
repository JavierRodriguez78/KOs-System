/* Freestanding C library for the bundled QuickJS (kernel/docs/browser-js.md).
   KOs defines all of it in kernel/user/js_runtime.c and js_math.c; there are no
   files, clocks, threads or system calls behind these names. */
#pragma once
#define NAN (__builtin_nan(""))
#define INFINITY (__builtin_inf())
#define HUGE_VAL (__builtin_huge_val())
#define M_PI 3.14159265358979323846
#define M_SQRT2 1.41421356237309504880
#define M_SQRT1_2 0.70710678118654752440
#define M_LN2 0.69314718055994530942
#define M_LN10 2.30258509299404568402
#define M_LOG2E 1.4426950408889634074
#define M_LOG10E 0.43429448190325182765
#define M_E 2.7182818284590452354
#define isnan(x) __builtin_isnan(x)
#define isinf(x) __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x) __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4
double fabs(double); double copysign(double, double);
double floor(double); double ceil(double); double trunc(double); double round(double);
double rint(double); double nearbyint(double); long lrint(double); long long llrint(double);
double fmod(double, double); double modf(double, double *); double fmin(double, double); double fmax(double, double);
double frexp(double, int *); double ldexp(double, int); double scalbn(double, int);
double sqrt(double); double cbrt(double); double hypot(double, double);
double exp(double); double expm1(double); double exp2(double); double pow(double, double);
double log(double); double log1p(double); double log2(double); double log10(double);
double sin(double); double cos(double); double tan(double);
double asin(double); double acos(double); double atan(double); double atan2(double, double);
double sinh(double); double cosh(double); double tanh(double);
double asinh(double); double acosh(double); double atanh(double);
