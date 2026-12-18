/* Output for the kcc test programs, the same with kcc and the host gcc:
   only putchar. Floating values are printed as rounded fixed point. */
#ifndef KT_H
#define KT_H
#ifndef __kcc__
#include <stdio.h>
#endif
static void kt_str(const char* s) { while (*s) putchar(*s++); }
static void kt_ull(unsigned long long v) {
    char b[24]; int n = 0;
    do { b[n++] = (char)('0' + (int)(v % 10u)); v /= 10u; } while (v);
    while (n) putchar(b[--n]);
}
static void kt_ll(long long v) { if (v < 0) { putchar('-'); kt_ull(0ull - (unsigned long long)v); } else kt_ull((unsigned long long)v); }
static void kt_int(int v) { kt_ll(v); }
static void kt_hex(unsigned v) {
    const char* d = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) putchar(d[(v >> i) & 15u]);
}
/* six decimals, rounded half away from zero */
static void kt_dbl(double v) {
    if (v != v) { kt_str("nan"); return; }
    if (v < 0) { putchar('-'); v = -v; }
    if (v > 9e15) { kt_str("big"); return; }
    long long i = (long long)v;
    long long f = (long long)((v - (double)i) * 1000000.0 + 0.5);
    if (f >= 1000000) { ++i; f -= 1000000; }
    kt_ll(i); putchar('.');
    for (long long d = 100000; d; d /= 10) putchar((char)('0' + (int)(f / d % 10)));
}
static void kt_nl(void) { putchar(10); }
#define KT(label, call) (kt_str(label), kt_str(" "), call, kt_nl())
#endif
